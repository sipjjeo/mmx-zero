// MMX-Zero built-in Web portal (v1.1.0)
//   - multi-threaded HTTP/1.1 server (one thread per connection, keep-alive, chunked bodies, case-insensitive headers)
//   - PIN protected REST API + modern single-page dashboard (overview / AI quota / stocks / app settings / live TTY console)
//   - all config mutations are queued and applied on the UI main thread via portalPoll() (thread safe)
//   - live Web TTY: bash on a PTY (posix_openpt), polled by the browser (raw byte stream, xterm-ish emulator in JS)
#include "portal.h"
#include "ui.h"
#include "eco.h"
#include "imu.h"
#include "camera.h"
#include "gfx.h"
#include "third_party/cJSON.h"
#include <thread>
#include <mutex>
#include <vector>
#include <atomic>
#include <algorithm>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <ifaddrs.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <strings.h>
#include <dirent.h>

volatile bool g_fetchReq = true;
volatile bool g_fetchFailing = true;
volatile long long g_lastFetchDoneMs = 0;

// ---------------------------------------------------------------- WiFi status (STA only; CardputerZero owns the WiFi link)
static std::string s_wifiSsid;
static bool s_wifiUp = false;
static std::string s_wifiIf;
static double s_wifiLast = -1000.0;
static double s_wifiSsidLast = -1000.0;
static bool s_wifiInit = false;

static std::string trimStr(std::string v) {
  while (!v.empty() && (v.back() == '\n' || v.back() == '\r' || v.back() == ' ' || v.back() == '\t')) v.pop_back();
  size_t i = 0; while (i < v.size() && (v[i] == ' ' || v[i] == '\t')) i++;
  return v.substr(i);
}
// ask NetworkManager (nmcli is installed on CardputerZero) for the active SSID; fall back to iwgetid
static std::string querySsid(const std::string& iface) {
  std::string cmd = "timeout 2 nmcli -t -f GENERAL.CONNECTION dev show " + iface + " 2>/dev/null | head -n1";
  FILE* p = popen(cmd.c_str(), "r");
  if (p) {
    char b[256]; std::string line;
    if (fgets(b, sizeof(b), p)) line = b;
    pclose(p);
    size_t c = line.find(':');
    if (c != std::string::npos) {
      std::string v = trimStr(line.substr(c + 1));
      if (!v.empty() && v != "--") return v;
    }
  }
  cmd = "timeout 2 iwgetid -r " + iface + " 2>/dev/null";
  p = popen(cmd.c_str(), "r");
  if (p) {
    char b[256]; std::string line;
    if (fgets(b, sizeof(b), p)) line = b;
    pclose(p);
    std::string v = trimStr(line);
    if (!v.empty()) return v;
  }
  return "";
}
void wifiRefresh(double nowF) {
  if (s_wifiInit && nowF - s_wifiLast < 1.0) return;
  s_wifiLast = nowF; s_wifiInit = true;
  std::string iface;
  if (access("/sys/class/net/wlan0/operstate", R_OK) == 0) iface = "wlan0";
  else {
    // pick first wireless-capable netdev (has /wireless subdir)
    DIR* d = opendir("/sys/class/net");
    if (d) { struct dirent* e; while ((e = readdir(d))) { if (e->d_name[0] == '.') continue; std::string w = std::string("/sys/class/net/") + e->d_name + "/wireless"; if (access(w.c_str(), F_OK) == 0) { iface = e->d_name; break; } } closedir(d); }
  }
  bool wasUp = s_wifiUp;
  if (iface.empty()) { s_wifiUp = false; s_wifiIf.clear(); s_wifiSsid.clear(); }
  else {
    s_wifiIf = iface;
    std::string statePath = "/sys/class/net/" + iface + "/operstate";
    std::string st;
    FILE* f = fopen(statePath.c_str(), "r");
    if (f) { char b[32] = {0}; if (fgets(b, sizeof(b), f)) st = trimStr(b); fclose(f); }
    bool up = (st == "up");
    s_wifiUp = up;
    if (up) {
      // nmcli popen() blocks the main loop for ~50-150ms: only ask every 20 s (or right after link up)
      if (!wasUp || s_wifiSsid.empty() || nowF - s_wifiSsidLast >= 20.0) {
        s_wifiSsidLast = nowF;
        std::string got = querySsid(iface);
        if (!got.empty()) s_wifiSsid = got;
      }
    } else {
      s_wifiSsid.clear();
    }
  }
  if (s_wifiUp && !wasUp) g_fetchReq = true;   // link came back up -> refresh data immediately
}
bool wifiUp() { return s_wifiUp; }
const std::string& wifiSsid() { return s_wifiSsid; }

static std::string s_pin;
static int s_port = 8080;
static int s_srv = -1;
static std::atomic<bool> s_run(false);
static std::atomic<int> s_conns(0);

enum PA { PA_ADD_ACC, PA_DEL_ACC, PA_ADD_STK, PA_DEL_STK, PA_CFG, PA_SCREEN, PA_ECO_STATE, PA_ACC_TOGGLE, PA_ACC_UPDATE };
struct PortalAction { int type = 0; AccountCfg acc; std::string sym; int idx = 0; std::string key; std::string val; double num = 0; int ival = 0; bool flag = false; };
static std::mutex s_mu;
static std::vector<PortalAction> s_queue;

static void genPin() {
  int fd = open("/dev/urandom", O_RDONLY);
  unsigned int v = 0;
  if (fd >= 0) { ssize_t r = read(fd, &v, sizeof(v)); (void)r; close(fd); }
  else v = (unsigned)time(NULL) ^ (unsigned)getpid();
  char b[16]; snprintf(b, sizeof(b), "%06u", 100000 + v % 900000);
  s_pin = b;
}
static bool pinOk(const std::string& p) { return p.size() == s_pin.size() && p == s_pin; }

// ---------------------------------------------------------------- misc helpers
static std::string urlDecode(const std::string& s) {
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '+') o += ' ';
    else if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
      char h[3] = {s[i + 1], s[i + 2], 0};
      o += (char)strtol(h, NULL, 16); i += 2;
    } else o += s[i];
  }
  return o;
}
static std::string lowerStr(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static std::string utf8Trunc(const std::string& s, size_t maxBytes) {
  if (s.size() <= maxBytes) return s;
  size_t i = 0, last = 0;
  while (i < s.size()) {
    unsigned char c = (unsigned char)s[i];
    size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (i + len > maxBytes) break;
    i += len; last = i;
  }
  return s.substr(0, last);
}
static std::string cleanText(const std::string& in, size_t maxBytes) {
  std::string o; o.reserve(in.size());
  for (unsigned char c : in) { if (c < 0x20 || c == 0x7f) continue; o += (char)c; }
  // trim
  size_t a = 0, b = o.size();
  while (a < b && (o[a] == ' ' || o[a] == '\t')) a++;
  while (b > a && (o[b - 1] == ' ' || o[b - 1] == '\t')) b--;
  return utf8Trunc(o.substr(a, b - a), maxBytes);
}
static std::string cleanKey(const std::string& in) {
  std::string o;
  for (unsigned char c : in) { if (c <= 0x20 || c == 0x7f) continue; o += (char)c; }
  if (o.size() > 256) o.resize(256);
  return o;
}
static bool isProvider(const std::string& p) {
  static const char* k[] = {"minimax", "deepseek", "kimi", "siliconflow", "openrouter", "doubao"};
  for (auto s : k) if (p == s) return true;
  return false;
}
static std::string providerName(const std::string& p) {
  if (p == "minimax") return "MiniMax";
  if (p == "deepseek") return "DeepSeek";
  if (p == "kimi") return "Kimi";
  if (p == "siliconflow") return "硅基流动";
  if (p == "openrouter") return "OpenRouter";
  if (p == "doubao") return "豆包方舟";
  return p;
}

struct ConfigRules { const char* key; int type; double lo, hi; };  // type: 0 int, 1 float, 2 bool
static const ConfigRules kCfgRules[] = {
  {"theme", 0, 1, 6}, {"pollSec", 0, 15, 3600}, {"brightness", 0, 10, 100}, {"eco", 2, 0, 1}, {"imu", 2, 0, 1},
  {"shakeEnabled", 2, 0, 1}, {"shakeThresh", 1, 1.2, 4.0}, {"declination", 1, -30, 30},
  {"hudColor", 0, 0, 1}, {"beep", 2, 0, 1}, {"stockBeep", 2, 0, 1}, {"stockAlertPct", 1, 0.5, 20},
  {"ecoIdleSec", 0, 15, 3600}, {"camRot180", 2, 0, 1}, {"camMirrorH", 2, 0, 1},
  {"camFov", 0, 0, 2}, {"camGrade", 0, 0, 4}
};
static bool parseBoolStr(const std::string& s, bool& out) {
  std::string v = lowerStr(s);
  if (v == "1" || v == "true" || v == "on" || v == "yes") { out = true; return true; }
  if (v == "0" || v == "false" || v == "off" || v == "no") { out = false; return true; }
  return false;
}

std::string getLanIp() {
  struct ifaddrs* ifa = NULL; std::string best;
  if (getifaddrs(&ifa) == 0) {
    for (struct ifaddrs* p = ifa; p; p = p->ifa_next) {
      if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
      if (!(p->ifa_flags & IFF_UP) || (p->ifa_flags & IFF_LOOPBACK)) continue;
      char b[32]; inet_ntop(AF_INET, &((struct sockaddr_in*)p->ifa_addr)->sin_addr, b, sizeof(b));
      std::string ip = b;
      if (ip.rfind("127.", 0) == 0) continue;
      if (p->ifa_flags & IFF_RUNNING) { best = ip; if (strncmp(b, "192.168.", 8) == 0 || strncmp(b, "10.", 3) == 0) break; }
      else if (best.empty()) best = ip;
    }
    freeifaddrs(ifa);
  }
  return best;
}
int portalPort() { return s_port; }
const std::string& portalPin() { return s_pin; }
bool portalRunning() { return s_run.load(); }
std::string portalUrl() { return "http://" + getLanIp() + ":" + std::to_string(s_port) + "/"; }

// ================================================================ HTTP core
struct HttpReq {
  std::string method, path, query, version, body;
  std::vector<std::pair<std::string, std::string>> headers;  // names lower-cased
  std::string header(const std::string& k) const {
    for (auto& h : headers) if (h.first == k) return h.second;
    return "";
  }
  std::string formVar(const std::string& key) const {
    size_t p = 0;
    while (p < body.size()) {
      size_t amp = body.find('&', p); if (amp == std::string::npos) amp = body.size();
      std::string kv = body.substr(p, amp - p);
      size_t eq = kv.find('=');
      if (eq != std::string::npos && kv.substr(0, eq) == key) return urlDecode(kv.substr(eq + 1));
      p = amp + 1;
    }
    return "";
  }
  std::string param(const std::string& key) const {
    // query first, then urlencoded body
    size_t p = 0;
    while (p < query.size()) {
      size_t amp = query.find('&', p); if (amp == std::string::npos) amp = query.size();
      std::string kv = query.substr(p, amp - p);
      size_t eq = kv.find('=');
      if (eq != std::string::npos && kv.substr(0, eq) == key) return urlDecode(kv.substr(eq + 1));
      p = amp + 1;
    }
    std::string v = formVar(key);
    if (!v.empty()) return v;
    // also allow JSON body
    if (!body.empty() && body[0] == '{') {
      cJSON* j = cJSON_Parse(body.c_str());
      if (j) {
        cJSON* it = cJSON_GetObjectItemCaseSensitive(j, key.c_str());
        std::string r;
        if (it) {
          if (cJSON_IsString(it)) r = it->valuestring;
          else if (cJSON_IsBool(it)) r = cJSON_IsTrue(it) ? "1" : "0";
          else if (cJSON_IsNumber(it)) { char b[40]; snprintf(b, sizeof(b), "%.6g", it->valuedouble); r = b; }
        }
        cJSON_Delete(j);
        return r;
      }
    }
    return "";
  }
  bool hasParam(const std::string& key) const {
    if (!param(key).empty()) return true;
    // distinguish empty-string value from missing: search raw
    if (query.find(key + "=") != std::string::npos) return true;
    if (!body.empty() && body.find(key + "=") != std::string::npos && body[0] != '{') return true;
    if (!body.empty() && body[0] == '{') {
      cJSON* j = cJSON_Parse(body.c_str());
      bool has = false;
      if (j) { has = cJSON_GetObjectItemCaseSensitive(j, key.c_str()) != NULL; cJSON_Delete(j); }
      return has;
    }
    return false;
  }
  bool keepAlive() const {
    std::string c = lowerStr(header("connection"));
    if (version == "HTTP/1.0") return c.find("keep-alive") != std::string::npos;
    return c.find("close") == std::string::npos;
  }
};

static const char* statusText(int code) {
  switch (code) {
    case 200: return "OK";
    case 204: return "No Content";
    case 302: return "Found";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    default: return "Error";
  }
}
static void sendAll(int fd, const std::string& s) {
  size_t off = 0;
  while (off < s.size()) {
    ssize_t n = send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
    if (n <= 0) { if (n < 0 && errno == EINTR) continue; break; }
    off += (size_t)n;
  }
}
static void sendHttp(int fd, int code, const std::string& ctype, const std::string& body, bool keep, const std::string& extraHeaders = "") {
  std::string h = "HTTP/1.1 " + std::to_string(code) + " " + statusText(code) + "\r\n";
  if (!ctype.empty()) h += "Content-Type: " + ctype + "\r\n";
  h += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  h += std::string("Connection: ") + (keep ? "keep-alive" : "close") + "\r\n";
  h += "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n";
  h += extraHeaders;
  h += "\r\n";
  sendAll(fd, h);
  if (!body.empty()) sendAll(fd, body);
}
static void sendJson(int fd, int code, cJSON* obj, bool keep) {
  char* s = cJSON_PrintUnformatted(obj);
  std::string body = s ? s : "{}";
  if (s) free(s);
  sendHttp(fd, code, "application/json; charset=utf-8", body, keep);
}
static void sendErr(int fd, int code, const std::string& msg, bool keep) {
  cJSON* r = cJSON_CreateObject();
  cJSON_AddBoolToObject(r, "ok", 0);
  cJSON_AddStringToObject(r, "error", msg.c_str());
  sendJson(fd, code, r, keep);
  cJSON_Delete(r);
}
static void sendOk(int fd, bool keep) {
  cJSON* r = cJSON_CreateObject();
  cJSON_AddBoolToObject(r, "ok", 1);
  sendJson(fd, 200, r, keep);
  cJSON_Delete(r);
}

// Parse one request out of cbuf. Returns 1 ok, 0 clean EOF, -1 error (errCode set).
static int readHttp(int fd, std::string& cbuf, HttpReq& rq, int& errCode) {
  errCode = 0;
  // ---- headers
  size_t hdrEnd = std::string::npos; size_t sepLen = 4;
  for (;;) {
    hdrEnd = cbuf.find("\r\n\r\n");
    if (hdrEnd != std::string::npos) { sepLen = 4; break; }
    size_t lf = cbuf.find("\n\n");
    if (lf != std::string::npos) { hdrEnd = lf; sepLen = 2; break; }
    if (cbuf.size() >= 32768) { errCode = 431; return -1; }
    char buf[4096];
    ssize_t n = recv(fd, buf, sizeof(buf), 0);
    if (n == 0) { if (cbuf.empty()) return 0; errCode = 400; return -1; }
    if (n < 0) { if (errno == EINTR) continue; if (cbuf.empty()) return 0; errCode = 400; return -1; }
    cbuf.append(buf, (size_t)n);
  }
  std::string head = cbuf.substr(0, hdrEnd);
  cbuf.erase(0, hdrEnd + sepLen);
  // ---- request line
  size_t eol = head.find('\n');
  std::string line = eol == std::string::npos ? head : head.substr(0, eol);
  if (!line.empty() && line.back() == '\r') line.pop_back();
  size_t sp1 = line.find(' '), sp2 = sp1 == std::string::npos ? std::string::npos : line.find(' ', sp1 + 1);
  if (sp1 == std::string::npos || sp2 == std::string::npos || sp2 == sp1 + 1) { errCode = 400; return -1; }
  rq.method = line.substr(0, sp1);
  std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
  rq.version = trimStr(line.substr(sp2 + 1));
  // absolute-form target
  if (target.rfind("http://", 0) == 0 || target.rfind("https://", 0) == 0) {
    size_t sl = target.find("//"); size_t slash = target.find('/', sl + 2);
    target = slash == std::string::npos ? "/" : target.substr(slash);
  }
  size_t qp = target.find('?');
  if (qp != std::string::npos) { rq.query = target.substr(qp + 1); rq.path = target.substr(0, qp); }
  else rq.path = target;
  // ---- headers
  size_t pos = eol == std::string::npos ? head.size() : eol + 1;
  while (pos < head.size()) {
    size_t nl = head.find('\n', pos);
    std::string l = head.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    pos = nl == std::string::npos ? head.size() : nl + 1;
    if (!l.empty() && l.back() == '\r') l.pop_back();
    if (l.empty()) continue;
    size_t col = l.find(':');
    if (col == std::string::npos) continue;
    std::string name = lowerStr(trimStr(l.substr(0, col)));
    std::string val = trimStr(l.substr(col + 1));
    rq.headers.push_back({name, val});
  }
  // ---- body
  std::string te = lowerStr(rq.header("transfer-encoding"));
  if (te.find("chunked") != std::string::npos) {
    for (;;) {
      size_t nl;
      while ((nl = cbuf.find("\r\n")) == std::string::npos) {
        if (cbuf.size() > 64) { errCode = 400; return -1; }
        char buf[4096]; ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) { errCode = 400; return -1; }
        cbuf.append(buf, (size_t)n);
      }
      size_t sz = strtoul(cbuf.substr(0, nl).c_str(), NULL, 16);
      cbuf.erase(0, nl + 2);
      if (sz > 65536) { errCode = 413; return -1; }
      if (sz == 0) {
        // trailer: read until empty line (ignore)
        for (;;) {
          size_t e = cbuf.find("\r\n");
          if (e == std::string::npos) { char buf[512]; ssize_t n = recv(fd, buf, sizeof(buf), 0); if (n <= 0) break; cbuf.append(buf, (size_t)n); continue; }
          bool emptyLine = (e == 0);
          cbuf.erase(0, e + 2);
          if (emptyLine) break;
        }
        break;
      }
      while (cbuf.size() < sz + 2) {
        char buf[4096]; ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) { errCode = 400; return -1; }
        cbuf.append(buf, (size_t)n);
      }
      rq.body.append(cbuf, 0, sz);
      cbuf.erase(0, sz + 2);
    }
  } else {
    std::string cl = rq.header("content-length");
    if (!cl.empty()) {
      char* end = NULL;
      unsigned long long len = strtoull(cl.c_str(), &end, 10);
      if (end == cl.c_str() || *end) { errCode = 400; return -1; }
      if (len > 65536) { errCode = 413; return -1; }
      while (cbuf.size() < len) {
        char buf[4096];
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) { errCode = 400; return -1; }
        cbuf.append(buf, (size_t)n);
      }
      rq.body = cbuf.substr(0, (size_t)len);
      cbuf.erase(0, (size_t)len);
    }
  }
  return 1;
}

// ================================================================ Live TTY (bash on a PTY)
static std::mutex s_ptyMu;
static int s_pty = -1;
static pid_t s_ptyPid = -1;
static std::string s_ptyBuf;
static unsigned long long s_ptySeq = 0;

static bool ptyEnsureLocked() {
  if (s_pty >= 0) return true;
  int m = posix_openpt(O_RDWR | O_NOCTTY);
  if (m < 0) return false;
  if (grantpt(m) != 0 || unlockpt(m) != 0) { close(m); return false; }
  char* sn = ptsname(m);
  if (!sn) { close(m); return false; }
  pid_t pid = fork();
  if (pid < 0) { close(m); return false; }
  if (pid == 0) {
    setsid();
    int s = open(sn, O_RDWR);
    if (s < 0) _exit(1);
    ioctl(s, TIOCSCTTY, 0);
    dup2(s, 0); dup2(s, 1); dup2(s, 2);
    if (s > 2) close(s);
    close(m);
    // reset inherited signal handlers (the app installs SIGINT/SIGTERM/SIGHUP)
    signal(SIGINT, SIG_DFL); signal(SIGTERM, SIG_DFL); signal(SIGHUP, SIG_DFL);
    signal(SIGQUIT, SIG_DFL); signal(SIGPIPE, SIG_DFL); signal(SIGCHLD, SIG_DFL);
    for (int fd = 3; fd < 256; fd++) close(fd);
    setenv("TERM", "xterm-256color", 1);
    setenv("COLORTERM", "truecolor", 1);
    execl("/bin/bash", "bash", "-i", (char*)NULL);
    execl("/bin/sh", "sh", "-i", (char*)NULL);
    _exit(127);
  }
  struct winsize ws; memset(&ws, 0, sizeof(ws)); ws.ws_row = 30; ws.ws_col = 100;
  ioctl(m, TIOCSWINSZ, &ws);
  fcntl(m, F_SETFL, fcntl(m, F_GETFL, 0) | O_NONBLOCK);
  fcntl(m, F_SETFD, FD_CLOEXEC);
  s_pty = m; s_ptyPid = pid;
  s_ptyBuf.clear(); s_ptySeq = 0;
  return true;
}
static void ptyCloseLocked() {
  if (s_pty >= 0) { close(s_pty); s_pty = -1; }
  if (s_ptyPid > 0) { kill(s_ptyPid, SIGHUP); int st; waitpid(s_ptyPid, &st, WNOHANG); s_ptyPid = -1; }
}
static void ptyDrainLocked() {
  if (s_pty < 0) return;
  char b[4096];
  for (;;) {
    ssize_t n = read(s_pty, b, sizeof(b));
    if (n > 0) { s_ptyBuf.append(b, (size_t)n); s_ptySeq += (unsigned long long)n; }
    else if (n < 0 && errno == EINTR) continue;
    else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
    else { ptyCloseLocked(); return; }
  }
  if (s_ptyBuf.size() > 131072) s_ptyBuf.erase(0, s_ptyBuf.size() - 65536);
  // child exited? drain once more, then tear the session down
  if (s_ptyPid > 0) {
    int st;
    if (waitpid(s_ptyPid, &st, WNOHANG) == s_ptyPid) {
      s_ptyPid = -1;
      for (;;) { ssize_t n = read(s_pty, b, sizeof(b)); if (n > 0) { s_ptyBuf.append(b, (size_t)n); s_ptySeq += (unsigned long long)n; } else break; }
      if (s_pty >= 0) { close(s_pty); s_pty = -1; }
      if (s_ptyBuf.size() > 131072) s_ptyBuf.erase(0, s_ptyBuf.size() - 65536);
    }
  }
}
static bool ptyWriteLocked(const std::string& d) {
  if (s_pty < 0 && !ptyEnsureLocked()) return false;
  size_t off = 0; int tries = 0;
  while (off < d.size()) {
    ssize_t n = write(s_pty, d.data() + off, d.size() - off);
    if (n > 0) { off += (size_t)n; continue; }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { if (++tries > 400) break; usleep(2000); continue; }
    if (n < 0 && errno == EINTR) continue;
    break;
  }
  return off == d.size();
}

// ================================================================ state snapshot
struct StateSnap {
  Config cfg;
  std::vector<AccountCfg> accCfg;
  std::vector<AccState> accSt;
  std::vector<StockQuote> stk;
  std::vector<std::string> stkCfg;
};
static StateSnap takeSnap() {
  StateSnap s;
  std::lock_guard<std::mutex> lk(g_dataMu);
  s.cfg = g_cfg; s.accCfg = g_cfg.accounts; s.accSt = g_accSt; s.stk = g_stk; s.stkCfg = g_cfg.stocks;
  return s;
}

static cJSON* winObj(const WindowState& w, long long nowS) {
  cJSON* o = cJSON_CreateObject();
  bool unk = w.unknown || w.usedPct < 0;
  cJSON_AddNumberToObject(o, "used", unk ? 0 : w.usedPct);
  cJSON_AddBoolToObject(o, "unknown", unk);
  cJSON_AddNumberToObject(o, "status", w.status);
  cJSON_AddNumberToObject(o, "resetIn", w.resetAt > nowS ? (double)(w.resetAt - nowS) : 0);
  cJSON_AddNumberToObject(o, "windowH", w.windowMs > 0 ? (double)(w.windowMs / 3600000.0) : 0);
  return o;
}

static cJSON* buildState() {
  StateSnap s = takeSnap();
  cJSON* r = cJSON_CreateObject();
  cJSON_AddStringToObject(r, "version", MMX_VERSION);
  std::string ip = getLanIp();
  cJSON_AddStringToObject(r, "ip", ip.c_str());
  cJSON_AddNumberToObject(r, "portal", s_port);
  cJSON_AddNumberToObject(r, "maxAccounts", MAX_ACCOUNTS);
  cJSON_AddNumberToObject(r, "maxStocks", MAX_STOCKS);
  cJSON* wifi = cJSON_CreateObject();
  cJSON_AddBoolToObject(wifi, "up", wifiUp());
  cJSON_AddStringToObject(wifi, "ssid", wifiSsid().c_str());
  cJSON_AddItemToObject(r, "wifi", wifi);

  const Config& c = s.cfg;
  cJSON* cfg = cJSON_CreateObject();
  cJSON_AddNumberToObject(cfg, "theme", c.theme);
  cJSON_AddNumberToObject(cfg, "pollSec", c.pollSec);
  cJSON_AddNumberToObject(cfg, "brightness", c.brightness);
  cJSON_AddBoolToObject(cfg, "eco", c.eco);
  cJSON_AddBoolToObject(cfg, "imu", c.imu);
  cJSON_AddBoolToObject(cfg, "shakeEnabled", c.shakeEnabled);
  cJSON_AddNumberToObject(cfg, "shakeThresh", c.shakeThresh);
  cJSON_AddNumberToObject(cfg, "imuMount", c.imuMount);
  cJSON_AddNumberToObject(cfg, "declination", c.declination);
  cJSON_AddNumberToObject(cfg, "hudColor", c.hudColor);
  cJSON_AddBoolToObject(cfg, "beep", c.beep);
  cJSON_AddBoolToObject(cfg, "stockBeep", c.stockBeep);
  cJSON_AddNumberToObject(cfg, "stockAlertPct", c.stockAlertPct);
  cJSON_AddNumberToObject(cfg, "ecoIdleSec", c.ecoIdleSec);
  cJSON_AddBoolToObject(cfg, "camRot180", c.camRot180);
  cJSON_AddBoolToObject(cfg, "camMirrorH", c.camMirrorH);
  cJSON_AddNumberToObject(cfg, "camFov", c.camFov);
  cJSON_AddNumberToObject(cfg, "camGrade", c.camGrade);
  cJSON_AddItemToObject(r, "cfg", cfg);

  cJSON* hw = cJSON_CreateObject();
  cJSON_AddBoolToObject(hw, "hasImu", g_imu.hasImu);
  cJSON_AddBoolToObject(hw, "hasMag", g_imu.hasMag);
  cJSON_AddBoolToObject(hw, "sim", g_imu.sim);
  cJSON_AddNumberToObject(hw, "mount", g_imu.mount);
  cJSON_AddStringToObject(hw, "mountLabel", imuMountLabel(g_imu.mount));
  cJSON_AddNumberToObject(hw, "steps", g_imu.steps);
  cJSON_AddNumberToObject(hw, "accRateHz", g_imu.accRateHz);
  cJSON_AddNumberToObject(hw, "gyrRateHz", g_imu.gyrRateHz);
  cJSON_AddNumberToObject(hw, "magRateHz", g_imu.magRateHz);
  cJSON_AddNumberToObject(hw, "roll", g_imu.roll);
  cJSON_AddNumberToObject(hw, "pitch", g_imu.pitch);
  cJSON_AddNumberToObject(hw, "heading", g_imu.heading);
  cJSON_AddNumberToObject(hw, "magField", g_imu.magField);
  cJSON_AddNumberToObject(hw, "gforce", g_imu.gforce);
  cJSON_AddBoolToObject(hw, "magValid", g_imu.magValid);
  cJSON_AddBoolToObject(hw, "magAnomaly", g_imu.magAnomaly);
  cJSON_AddBoolToObject(hw, "camAvailable", camAvailable());
  cJSON_AddBoolToObject(hw, "camEnabled", camEnabled());
  cJSON_AddStringToObject(hw, "camDev", camDevName());
  cJSON_AddBoolToObject(hw, "hasBl", g_ecoProbe.hasBl);
  cJSON_AddBoolToObject(hw, "canDim", g_ecoProbe.canDim);
  cJSON_AddNumberToObject(hw, "blCur", g_ecoProbe.blCur);
  cJSON_AddNumberToObject(hw, "blMax", g_ecoProbe.blMax);
  cJSON_AddBoolToObject(hw, "hasBat", g_ecoProbe.hasBat);
  cJSON_AddNumberToObject(hw, "batPct", g_ecoProbe.batPct);
  cJSON_AddNumberToObject(hw, "batVolt", g_ecoProbe.batVoltV);
  cJSON_AddNumberToObject(hw, "batCur", g_ecoProbe.batCurMa);
  cJSON_AddBoolToObject(hw, "hasThermal", g_ecoProbe.hasThermal);
  cJSON_AddNumberToObject(hw, "cpuTemp", g_ecoProbe.cpuTempC);
  cJSON_AddStringToObject(hw, "hwId", g_ecoProbe.hwId.c_str());
  cJSON_AddStringToObject(hw, "rtc", g_ecoProbe.rtcName.c_str());
  cJSON_AddItemToObject(r, "hw", hw);

  cJSON* eco = cJSON_CreateObject();
  cJSON_AddBoolToObject(eco, "enabled", g_ecoEnabled);
  cJSON_AddNumberToObject(eco, "state", g_ecoState);
  cJSON_AddStringToObject(eco, "stateName", ecoStateName(g_ecoState));
  cJSON_AddBoolToObject(eco, "blank", g_ecoBlank);
  std::string probe = ecoProbeSummary();
  cJSON_AddStringToObject(eco, "probe", probe.c_str());
  cJSON_AddItemToObject(r, "eco", eco);

  int scr = 0, sub = 0; uiGetState(&scr, &sub);
  cJSON* screen = cJSON_CreateObject();
  cJSON_AddNumberToObject(screen, "screen", scr);
  cJSON_AddNumberToObject(screen, "imuSub", sub);
  cJSON_AddItemToObject(r, "screen", screen);

  cJSON* fetch = cJSON_CreateObject();
  cJSON_AddBoolToObject(fetch, "failing", g_fetchFailing);
  cJSON_AddNumberToObject(fetch, "lastDoneMs", (double)g_lastFetchDoneMs);
  cJSON_AddItemToObject(r, "fetch", fetch);

  long long nowS = nowSec();
  cJSON* acc = cJSON_CreateArray();
  for (size_t i = 0; i < s.accCfg.size(); i++) {
    const AccountCfg& a = s.accCfg[i];
    cJSON* o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "idx", (double)i);
    cJSON_AddStringToObject(o, "provider", a.provider.c_str());
    cJSON_AddStringToObject(o, "pname", providerName(a.provider).c_str());
    cJSON_AddStringToObject(o, "label", a.label.c_str());
    cJSON_AddStringToObject(o, "masked", maskKey(a.key).c_str());
    cJSON_AddStringToObject(o, "region", a.region.empty() ? "cn" : a.region.c_str());
    cJSON_AddBoolToObject(o, "enabled", a.enabled);
    cJSON_AddStringToObject(o, "kind", "unknown");
    cJSON_AddBoolToObject(o, "ok", false);
    cJSON_AddBoolToObject(o, "stale", true);
    if (i < s.accSt.size()) {
      const AccState& st = s.accSt[i];
      const char* kn = st.kind == ACC_WINDOW ? "window" : st.kind == ACC_BALANCE ? "balance" : st.kind == ACC_UNSUPPORTED ? "unsupported" : "unknown";
      cJSON_ReplaceItemInObject(o, "kind", cJSON_CreateString(kn));
      cJSON_ReplaceItemInObject(o, "ok", cJSON_CreateBool(st.ok));
      cJSON_ReplaceItemInObject(o, "stale", cJSON_CreateBool(st.stale || !st.ok));
      cJSON_AddStringToObject(o, "err", st.err);
      cJSON_AddNumberToObject(o, "latencyMs", st.latencyMs);
      cJSON_AddNumberToObject(o, "fetchedAgo", st.fetchedAt > 0 && nowS > st.fetchedAt ? (double)(nowS - st.fetchedAt) : -1);
      cJSON_AddNumberToObject(o, "balance", st.balance);
      cJSON_AddStringToObject(o, "currency", st.currency);
      cJSON_AddBoolToObject(o, "available", st.available);
      cJSON_AddStringToObject(o, "source", st.source);
      cJSON_AddStringToObject(o, "note", st.note);
      cJSON_AddItemToObject(o, "w5", winObj(st.w5, nowS));
      cJSON_AddItemToObject(o, "wk", winObj(st.wk, nowS));
    }
    cJSON_AddItemToArray(acc, o);
  }
  cJSON_AddItemToObject(r, "acc", acc);

  cJSON* stk = cJSON_CreateArray();
  for (size_t i = 0; i < s.stkCfg.size(); i++) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "idx", (double)i);
    cJSON_AddStringToObject(o, "sym", s.stkCfg[i].c_str());
    cJSON_AddBoolToObject(o, "ok", false);
    cJSON_AddStringToObject(o, "priceText", "—");
    cJSON_AddStringToObject(o, "pctText", "");
    if (i < s.stk.size()) {
      const StockQuote& q = s.stk[i];
      cJSON_ReplaceItemInObject(o, "ok", cJSON_CreateBool(q.ok));
      cJSON_AddStringToObject(o, "name", q.name);
      cJSON_AddStringToObject(o, "code", q.code);
      cJSON_AddStringToObject(o, "mkt", q.mkt);
      cJSON_AddBoolToObject(o, "stale", q.stale);
      cJSON_AddNumberToObject(o, "price", q.price);
      cJSON_AddNumberToObject(o, "pct", q.pct);
      cJSON_AddNumberToObject(o, "chg", q.chg);
      if (q.ok) {
        char pt[64], ct[64];
        snprintf(pt, sizeof(pt), "%s%.*f", q.cur, (int)q.dec, q.price);
        snprintf(ct, sizeof(ct), "%+.2f%%", q.pct);
        cJSON_ReplaceItemInObject(o, "priceText", cJSON_CreateString(pt));
        cJSON_ReplaceItemInObject(o, "pctText", cJSON_CreateString(ct));
      }
    }
    cJSON_AddItemToArray(stk, o);
  }
  cJSON_AddItemToObject(r, "stk", stk);
  return r;
}

// ================================================================ HTML pages
static std::string pinPage(const std::string& err) {
  std::string h;
  h += "<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>";
  h += "<title>MMX-Zero 门户</title><style>";
  h += "*{box-sizing:border-box}body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;background:radial-gradient(900px 500px at 20% 0%,#0f2a33 0%,#070d13 60%);color:#dbe7f2;font:15px/1.5 -apple-system,'PingFang SC','Microsoft YaHei',system-ui,sans-serif}";
  h += ".box{width:min(92vw,360px);background:#0e1a26;border:1px solid #1c3348;border-radius:16px;padding:26px 22px;box-shadow:0 20px 60px rgba(0,0,0,.45)}";
  h += ".logo{font-size:20px;font-weight:700;letter-spacing:.5px}.logo i{color:#30e6aa;font-style:normal}.sub{color:#7e9bb3;font-size:12px;margin:4px 0 18px}";
  h += "input{width:100%;font:600 22px/1 monospace;letter-spacing:8px;text-align:center;padding:12px;border-radius:10px;border:1px solid #24405a;background:#0a141e;color:#e9f4ff;outline:none}";
  h += "input:focus{border-color:#30e6aa}button{width:100%;margin-top:12px;padding:11px;border-radius:10px;border:0;background:linear-gradient(90deg,#19b88a,#30e6aa);color:#05251d;font-weight:700;font-size:15px;cursor:pointer}";
  h += ".err{color:#ff7b7b;font-size:13px;margin-top:10px;text-align:center}.tip{color:#6b8ba5;font-size:12px;margin-top:14px;text-align:center}";
  h += "</style></head><body><div class='box'><div class='logo'><i>◆</i> MMX-Zero</div><div class='sub'>CardputerZero 控制台 · " MMX_VERSION "</div>";
  h += "<form method='get' action='/'><input name='pin' inputmode='numeric' pattern='[0-9]*' maxlength='6' autocomplete='off' autofocus placeholder='PIN'><button>进入</button></form>";
  if (!err.empty()) h += "<div class='err'>" + err + "</div>";
  h += "<div class='tip'>请输入设备屏幕「系统 → Web 门户」显示的 6 位 PIN（每次启动随机）</div></div></body></html>";
  return h;
}

static const char* APP_CSS = R"CSS(
*{box-sizing:border-box}
html,body{margin:0}
body{background:#070d13;color:#dbe7f2;font:14px/1.55 -apple-system,"PingFang SC","Microsoft YaHei",system-ui,sans-serif;-webkit-font-smoothing:antialiased}
.top{display:flex;align-items:center;justify-content:space-between;gap:10px;padding:12px 16px;background:linear-gradient(135deg,#0c1c28,#0a131c);border-bottom:1px solid #17293a;position:sticky;top:0;z-index:6;flex-wrap:wrap}
.brand{display:flex;align-items:center;gap:8px;font-size:17px;font-weight:700;letter-spacing:.4px}
.brand i{color:#30e6aa;font-style:normal}
.ver{font-size:11px;padding:1px 8px;border-radius:9px;background:#103129;color:#30e6aa;border:1px solid #1b5b4a;font-weight:600}
.pills{display:flex;gap:6px;flex-wrap:wrap;justify-content:flex-end}
.pill{font-size:12px;padding:3px 10px;border-radius:20px;background:#10202e;border:1px solid #1e3448;color:#9fc2dc;white-space:nowrap}
.pill.ok{color:#30e6aa;border-color:#1d5a4a;background:#0d2a22}
.pill.bad{color:#ff7373;border-color:#5a2020;background:#2a1414}
.pill.warn{color:#ffb02c;border-color:#5a441d;background:#2a2210}
nav.tabs{display:flex;gap:2px;padding:8px 12px 0;overflow-x:auto;border-bottom:1px solid #15263a;position:sticky;top:52px;background:#070d13;z-index:5;scrollbar-width:none}
nav.tabs::-webkit-scrollbar{display:none}
nav.tabs button{background:transparent;border:0;color:#7e9bb3;padding:9px 14px;font:inherit;font-size:14px;cursor:pointer;border-bottom:2px solid transparent;white-space:nowrap;border-radius:8px 8px 0 0}
nav.tabs button:hover{color:#cfe4f5;background:#0d1a26}
nav.tabs button.on{color:#30e6aa;border-bottom-color:#30e6aa}
main{padding:14px;max-width:1080px;margin:0 auto}
section{display:none}section.on{display:block}
.card{background:#0e1a26;border:1px solid #1a2e42;border-radius:14px;padding:14px;margin-bottom:12px}
.card h3{margin:0 0 10px;font-size:12px;color:#7fa6c4;font-weight:700;letter-spacing:.5px;display:flex;align-items:center;gap:8px;flex-wrap:wrap}
.card h3 .n{font-weight:600;color:#5b7d97;letter-spacing:0}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(140px,1fr));gap:10px}
.stat{background:#0b1622;border:1px solid #172a3d;border-radius:10px;padding:9px 12px;min-width:0}
.stat .k{font-size:11px;color:#6b8ba5}
.stat .v{font-size:16px;font-weight:600;margin-top:2px;color:#e6f1fa;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.v.ok{color:#30e6aa}.v.warn{color:#ffb02c}.v.bad{color:#ff7373}
.btn{background:#122436;border:1px solid #24435f;color:#cfe4f5;border-radius:8px;padding:7px 12px;font:inherit;font-size:13px;cursor:pointer;white-space:nowrap}
.btn:hover{border-color:#30e6aa;color:#30e6aa}
.btn.pri{background:linear-gradient(90deg,#18b487,#30e6aa);border:0;color:#05251d;font-weight:700}
.btn.danger{color:#ff8a8a;border-color:#4a2525}
.btn.danger:hover{border-color:#ff7373}
.btn.sm{padding:4px 9px;font-size:12px}
.btn.on{border-color:#30e6aa;color:#30e6aa;background:#0f2c25}
.row{display:flex;gap:8px;flex-wrap:wrap;align-items:center}
.sp{flex:1}
.muted{color:#6b8ba5;font-size:13px}
.dim{color:#7e9bb3}
.mono{font-family:ui-monospace,Menlo,Consolas,monospace;font-size:12px}
.err{color:#ff8a8a;font-size:13px;margin-top:4px}
.empty{color:#6b8ba5;padding:14px;text-align:center;border:1px dashed #1f3549;border-radius:10px}
.acc{border:1px solid #1a2e42;border-radius:12px;padding:10px 12px;margin-bottom:8px;background:#0b1622}
.acc.off{opacity:.62}
.acc-h{display:flex;align-items:center;gap:8px;flex-wrap:wrap}
.acc-h b.aname{color:#e6f1fa}
.badge{font-size:11px;font-weight:700;padding:2px 8px;border-radius:6px;background:#13324a;color:#7cc8ff}
.chip{font-size:11px;padding:1px 7px;border-radius:6px;background:#122030;color:#8fb0c9;border:1px solid #1e3448}
.acc-b{margin-top:8px}
.urow{display:flex;align-items:center;gap:8px;margin-top:5px;font-size:12px}
.ul{width:64px;color:#7e9bb3;flex:none}
.bar{flex:1;height:8px;border-radius:6px;background:#152738;overflow:hidden;min-width:60px}
.bar i{display:block;height:100%;border-radius:6px;background:#30e6aa}
.bar i.amber{background:#ffb02c}.bar i.red{background:#ff6b6b}
.uv{width:44px;text-align:right;font-weight:700;font-variant-numeric:tabular-nums}
.ur{color:#6b8ba5;min-width:64px;text-align:right}
.bal b{font-size:20px;color:#e6f1fa}
.stk{display:flex;align-items:center;gap:10px;padding:9px 12px;border:1px solid #1a2e42;border-radius:10px;margin-bottom:7px;background:#0b1622}
.stkp{text-align:right;font-variant-numeric:tabular-nums}
.up{color:#ff5d5d}.down{color:#2fd28a}
input,select,textarea{background:#0a141e;color:#e3eef8;border:1px solid #24405a;border-radius:8px;padding:7px 9px;font:inherit;font-size:13px;outline:none;min-width:0}
input:focus,select:focus{border-color:#30e6aa}
.field{display:flex;flex-direction:column;gap:4px;margin-bottom:10px}
.field label{font-size:12px;color:#7e9bb3}
.field .hint{font-size:11px;color:#5b7d97}
#addacc{display:grid;grid-template-columns:1fr 1fr;gap:8px;margin-top:10px}
#addacc .full{grid-column:1/-1}
#addacc .keyrow{grid-column:1/-1;display:flex;gap:6px}
#addacc .keyrow input{flex:1}
@media(max-width:560px){#addacc{grid-template-columns:1fr}}
.sw{position:relative;display:inline-block;width:40px;height:22px;flex:none}
.sw input{opacity:0;width:0;height:0}
.sw span{position:absolute;inset:0;background:#22374b;border-radius:20px;transition:.15s;cursor:pointer}
.sw span:before{content:"";position:absolute;width:16px;height:16px;left:3px;top:3px;background:#9fb9cf;border-radius:50%;transition:.15s}
.sw input:checked+span{background:#1c6b57}
.sw input:checked+span:before{transform:translateX(18px);background:#30e6aa}
.tg{display:flex;align-items:center;justify-content:space-between;gap:10px;padding:9px 0;border-bottom:1px dashed #17293a}
.tg:last-child{border-bottom:0}
.tg .t{font-size:13px}.tg .d{font-size:11px;color:#6b8ba5}
.tg .ctl{flex:none;min-width:130px;text-align:right}
.tg .ctl input[type=number],.tg .ctl select{width:130px}
.tg .ctl input[type=range]{width:132px;padding:0;vertical-align:middle}
.tg .ctl .val{font-variant-numeric:tabular-nums;color:#30e6aa;font-weight:600;min-width:44px;display:inline-block}
.tg .ctl .rng{display:flex;align-items:center;gap:6px;justify-content:flex-end}
.screens{display:grid;grid-template-columns:repeat(auto-fill,minmax(92px,1fr));gap:8px}
#termbox{background:#05090e;border:1px solid #1a2e42;border-radius:12px;padding:8px;overflow:auto;height:62vh;min-height:320px}
#term{display:block;margin:0;font:13px/1.35 ui-monospace,Menlo,Consolas,"DejaVu Sans Mono",monospace;color:#cfe6d9;white-space:pre;outline:none;caret-color:transparent;min-height:100%}
.t-ok{color:#30e6aa !important}.t-bad{color:#ff8a8a !important}
#toast{position:fixed;left:50%;bottom:22px;transform:translate(-50%,20px);background:#12312a;border:1px solid #1e6b57;color:#8ff0d2;padding:9px 16px;border-radius:10px;font-size:13px;opacity:0;pointer-events:none;transition:.2s;z-index:20;max-width:88vw}
#toast.show{opacity:1;transform:translate(-50%,0)}
#toast.bad{background:#321818;border-color:#6b2a2a;color:#ffb0b0}
)CSS";

static const char* APP_JS = R"JS(
const PIN="__PIN__";
const $=s=>document.querySelector(s), $$=s=>Array.from(document.querySelectorAll(s));
const esc=s=>String(s==null?'':s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
let S=null,cfgDirty=false,curTab='overview';
function toast(m,c){const t=$('#toast');t.textContent=m;t.className='show '+(c||'');clearTimeout(toast._h);toast._h=setTimeout(()=>t.className='',2400);}
async function api(path,opts){const sep=path.indexOf('?')>=0?'&':'?';const url=path+sep+'pin='+encodeURIComponent(PIN);const o=Object.assign({cache:'no-store'},opts||{});let r;try{r=await fetch(url,o);}catch(e){return{ok:false,status:0,j:{ok:false,error:'网络错误'},t:''};}let t='';try{t=await r.text();}catch(e){}let j=null;try{j=JSON.parse(t);}catch(e){}return{ok:r.ok,status:r.status,j:j,t:t};}
function postJson(p,o){return api(p,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(o||{})});}
function postForm(p,o){return api(p,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(o||{}).toString()});}
window.remote=async function(target,extra){const r=await postJson('/api/screen',Object.assign({target:target},extra||{}));if(r.ok&&r.j&&r.j.ok){toast('设备已切到: '+target);setTimeout(loadState,250);}else toast((r.j&&r.j.error)||'切换失败','bad');};
function fmtDur(s){s=Math.round(s);if(s<=0)return '已重置';const d=Math.floor(s/86400),h=Math.floor(s%86400/3600),m=Math.floor(s%3600/60);if(d>0)return d+'d'+h+'h';if(h>0)return h+'h'+m+'m';return m+'m';}
const SCREENS=[['home','首页'],['imu','IMU 实时'],['compass','指南针'],['hud','HUD AR'],['att','姿态仪'],['cal','校准'],['gest','体感'],['eco','ECO'],['sys','系统'],['portal','门户页'],['theme','主题选择']];
function renderTop(){const w=S.wifi,e=S.eco;const v=$('#ver');if(v)v.textContent='v'+S.version;
const p=$('#pills');if(p)p.innerHTML='<span class="pill '+(w.up?'ok':'bad')+'">'+(w.up?('WiFi '+(w.ssid?esc(w.ssid):'已连接')):'WiFi 未连接')+'</span>'+
'<span class="pill">'+esc(S.ip)+':'+S.portal+'</span>'+
'<span class="pill '+(e.enabled?'':'warn')+'">ECO '+esc(e.stateName)+(e.enabled?'':' · 关')+'</span>'+
'<span class="pill">主题 '+S.cfg.theme+'</span>';}
function stat(k,v,cls){return '<div class="stat"><div class="k">'+esc(k)+'</div><div class="v '+(cls||'')+'">'+v+'</div></div>';}
function renderOverview(){const h=S.hw,e=S.eco,el=$('#ovstats');if(!el)return;
const bat=h.hasBat?(h.batPct+'%'):'—';const t=h.hasThermal?(h.cpuTemp.toFixed(1)+' °C'):'—';
const imuTxt=h.hasImu?('BMI270'+(h.hasMag?'+BMM150':'')+(h.sim?' (模拟)':'')):'未检测到';
const ecoCol=e.blank?'warn':(e.enabled?'ok':'');
el.innerHTML=
 stat('设备地址',esc(S.ip)+':'+S.portal)+
 stat('固件版本','v'+esc(S.version))+
 stat('WiFi',esc(S.wifi.ssid||(S.wifi.up?'已连接':'未连接')),S.wifi.up?'ok':'bad')+
 stat('电池',esc(bat)+(h.hasBat&&h.batVolt>0?' · '+h.batVolt.toFixed(2)+'V':''))+
 stat('CPU 温度',esc(t))+
 stat('背光',esc(h.canDim?(h.blCur+'/'+h.blMax+' ('+S.cfg.brightness+'%)'):'不可调'))+
 stat('ECO 状态',esc(e.stateName)+(e.enabled?'':' (已关)'),ecoCol)+
 stat('IMU',esc(imuTxt),h.hasImu?'ok':'bad')+
 stat('姿态 Roll/Pitch',h.hasImu?(h.roll.toFixed(1)+'° / '+h.pitch.toFixed(1)+'°'):'—')+
 stat('磁航向',h.hasImu&&h.hasMag?(h.heading.toFixed(1)+'°'):'—')+
 stat('加速度 |a|',h.hasImu?(h.gforce.toFixed(2)+' g'):'—')+
 stat('IMU 安装方向',esc(h.mountLabel)+' ('+h.mount+')')+
 stat('IMU 采样率',h.hasImu?(Math.round(h.accRateHz)+'/'+Math.round(h.gyrRateHz)+'/'+Math.round(h.magRateHz)+' Hz'):'—')+
 stat('步数',h.steps>=0?String(h.steps):'n/a')+
 stat('摄像头',h.camAvailable?(h.camEnabled?'已开启':'待机'):'未检测到',h.camEnabled?'ok':'')+
 stat('ECO 可用性',esc(e.probe))+
 stat('轮询间隔',S.cfg.pollSec+' s')+
 stat('数据拉取',S.fetch.failing?'有失败项':'正常',S.fetch.failing?'warn':'ok')+
 stat('硬件 ID',esc(h.hwId||'—'))+
 stat('RTC',esc(h.rtc||'—'));
const sc=$('#ovscreens');if(sc)sc.innerHTML=SCREENS.map(x=>'<button class="btn" onclick="remote(\''+x[0]+'\')">'+x[1]+'</button>').join('')+
 '<button class="btn '+(h.camEnabled?'on':'')+'" onclick="remote(\'cam\',{on:'+(h.camEnabled?0:1)+'})">相机 AR '+(h.camEnabled?'关':'开')+'</button>';
}
function pctCls(u){return u>=90?'red':(u>=70?'amber':'ok');}
function bar(u){return '<div class="bar"><i class="'+pctCls(u)+'" style="width:'+Math.max(0,Math.min(100,u))+'%"></i></div>';}
function renderAcc(){const el=$('#acclist');if(!el)return;
$('#accCount').textContent=S.acc.length+' / '+S.maxAccounts;
if(!S.acc.length){el.innerHTML='<div class="empty">还没有 AI 额度账号，在下方填写 API Key 添加。</div>';}
else el.innerHTML=S.acc.map(a=>{
 let body='';
 if(!a.enabled)body='<div class="muted">已停用（不参与拉取）</div>';
 else if(a.kind==='unsupported')body='<div class="muted">仅保存 Key，该厂商暂不支持额度查询</div>';
 else if(a.kind==='window'){
   let s='';
   if(a.w5&&!a.w5.unknown)s+='<div class="urow"><span class="ul">5 小时</span>'+bar(a.w5.used)+'<span class="uv">'+Math.round(a.w5.used)+'%</span><span class="ur">'+(a.w5.resetIn>0?('重置 '+fmtDur(a.w5.resetIn)):'')+'</span></div>';
   if(a.wk&&!a.wk.unknown)s+='<div class="urow"><span class="ul">本周</span>'+bar(a.wk.used)+'<span class="uv">'+Math.round(a.wk.used)+'%</span><span class="ur">'+(a.wk.resetIn>0?('重置 '+fmtDur(a.wk.resetIn)):'')+'</span></div>';
   body=s||'<div class="muted">暂无用量数据</div>';
 } else if(a.kind==='balance'){
   const sym=a.currency==='CNY'?'¥':(a.currency==='USD'?'$':(a.currency||''));
   body='<div class="bal"><b>'+esc(sym+' '+(+a.balance).toFixed(2))+'</b>'+(a.available?'':' <span class="err">余额不足</span>')+'</div>';
 } else body='<div class="muted">暂无数据（点击「立即刷新额度与行情」拉取）</div>';
 if(a.enabled&&!a.ok&&a.kind!=='unsupported')body+='<div class="err">'+esc(a.err||'获取失败')+(a.stale?' · 显示上次缓存':'')+'</div>';
 return '<div class="acc'+(a.enabled?'':' off')+'"><div class="acc-h"><span class="badge">'+esc(a.pname)+'</span><b class="aname">'+esc(a.label||a.pname)+'</b><span class="mono dim">'+esc(a.masked)+'</span><span class="chip">'+esc(a.region)+'</span><span class="sp"></span>'+
 '<label class="sw" title="启用/停用"><input type="checkbox" '+(a.enabled?'checked':'')+' onchange="accToggle('+a.idx+',this.checked)"><span></span></label>'+
 '<button class="btn sm" onclick="accEdit('+a.idx+')">编辑</button><button class="btn sm danger" onclick="accDel('+a.idx+')">删除</button></div>'+
 '<div class="acc-b">'+body+'</div></div>';
}).join('');
const f=$('#addacc');if(f)f.style.display=S.acc.length>=S.maxAccounts?'none':'grid';
const w=$('#accFull');if(w)w.style.display=S.acc.length>=S.maxAccounts?'block':'none';}
window.accDel=async i=>{if(!confirm('确认删除这个账号？'))return;const r=await postJson('/api/acc/del',{idx:i});if(r.ok&&r.j&&r.j.ok){toast('已删除');setTimeout(loadState,250);}else toast((r.j&&r.j.error)||'删除失败','bad');};
window.accToggle=async(i,on)=>{const r=await postJson('/api/acc/toggle',{idx:i,enabled:on?1:0});if(r.ok&&r.j&&r.j.ok){toast(on?'已启用':'已停用');setTimeout(loadState,250);}else toast((r.j&&r.j.error)||'操作失败','bad');};
window.accEdit=async i=>{const a=S.acc[i];const label=prompt('标签名称（留空保持原标签）',a.label||'');if(label===null)return;const r=await postJson('/api/acc/update',{idx:i,label:label});if(r.ok&&r.j&&r.j.ok){toast('已更新');setTimeout(loadState,250);}else toast((r.j&&r.j.error)||'更新失败','bad');};
function renderStk(){const el=$('#stklist');if(!el)return;$('#stkCount').textContent=S.stk.length+' / '+S.maxStocks;
if(!S.stk.length){el.innerHTML='<div class="empty">还没有自选股。</div>';return;}
el.innerHTML=S.stk.map(q=>{const up=q.pct>=0;return '<div class="stk"><div><b>'+esc(q.name||q.sym)+'</b><div class="mono dim">'+esc(q.sym)+'</div></div><div class="sp"></div><div class="stkp"><b>'+esc(q.priceText||'—')+'</b><div class="'+(up?'up':'down')+'">'+esc(q.pctText||'')+'</div></div><button class="btn sm danger" onclick="stkDel('+q.idx+')">删除</button></div>';}).join('');
const f=$('#addstk');if(f)f.style.display=S.stk.length>=S.maxStocks?'none':'flex';}
window.stkDel=async i=>{if(!confirm('删除该自选股？'))return;const r=await postJson('/api/stk/del',{idx:i});if(r.ok&&r.j&&r.j.ok){toast('已删除');setTimeout(loadState,250);}else toast((r.j&&r.j.error)||'删除失败','bad');};
function fmtN(v,d){const n=parseFloat(v);if(!isFinite(n))return '';let s=n.toFixed(d);if(s.indexOf('.')>=0)s=s.replace(/0+$/,'').replace(/\.$/,'');return s;}
function updLabels(){const m=[['c_bright','l_bright','%',0],['c_shakeT','l_shakeT','',1],['c_decl','l_decl','°',1],['c_salert','l_salert','%',1],['c_poll','l_poll',' s',0],['c_idle','l_idle',' s',0]];m.forEach(x=>{const a=$('#'+x[0]),b=$('#'+x[1]);if(a&&b)b.textContent=fmtN(a.value,x[3])+x[2];});}
function syncCfg(){if(cfgDirty||!S)return;const c=S.cfg;const set=(id,v)=>{const e=$(id);if(e&&document.activeElement!==e)e.value=v;};
set('#c_theme',c.theme);set('#c_bright',fmtN(c.brightness,0));set('#c_hud',c.hudColor);set('#c_poll',fmtN(c.pollSec,0));
set('#c_shakeT',fmtN(c.shakeThresh,1));set('#c_decl',fmtN(c.declination,1));set('#c_salert',fmtN(c.stockAlertPct,1));set('#c_idle',fmtN(c.ecoIdleSec,0));
$('#c_imu').checked=c.imu;$('#c_shake').checked=c.shakeEnabled;$('#c_eco').checked=c.eco;$('#c_beep').checked=c.beep;$('#c_sbeep').checked=c.stockBeep;
$('#c_camrot').checked=c.camRot180;$('#c_cammir').checked=c.camMirrorH;
set('#c_camfov',String(c.camFov));set('#c_camgrade',String(c.camGrade));
updLabels();
const hi=$('#hwInfo');if(hi)hi.textContent='IMU '+(S.hw.hasImu?'BMI270'+(S.hw.hasMag?'+BMM150':''):'无')+' · 采样 '+(Math.round(S.hw.accRateHz)+'/'+Math.round(S.hw.gyrRateHz)+'/'+Math.round(S.hw.magRateHz))+' Hz · 步数 '+(S.hw.steps>=0?S.hw.steps:'n/a')+' · '+(S.eco.probe||'');
const es=$('#c_ecost');if(es&&document.activeElement!==es)es.value=String(S.eco.state);
}
async function loadState(){const r=await api('/api/state');if(!r.ok){if(r.status===403){location.href='/';}return;}S=r.j;renderTop();renderOverview();renderAcc();renderStk();syncCfg();}
window.loadState=loadState;
$('#cfgform').addEventListener('input',()=>{cfgDirty=true;updLabels();});
$('#cfgform').addEventListener('change',()=>{cfgDirty=true;updLabels();});
$('#cfgsave').onclick=async()=>{
 const v={theme:+$('#c_theme').value,brightness:+$('#c_bright').value,hudColor:+$('#c_hud').value,pollSec:+$('#c_poll').value,
  imu:$('#c_imu').checked,shakeEnabled:$('#c_shake').checked,shakeThresh:+$('#c_shakeT').value,declination:+$('#c_decl').value,
  eco:$('#c_eco').checked,ecoIdleSec:+$('#c_idle').value,beep:$('#c_beep').checked,stockBeep:$('#c_sbeep').checked,stockAlertPct:+$('#c_salert').value,
  camRot180:$('#c_camrot').checked,camMirrorH:$('#c_cammir').checked,
  camFov:+$('#c_camfov').value,camGrade:+$('#c_camgrade').value};
 const r=await postJson('/api/cfg',v);
 if(r.ok&&r.j&&r.j.ok){cfgDirty=false;toast('设置已保存并在设备上生效');setTimeout(loadState,300);}else toast((r.j&&r.j.error)||'保存失败','bad');
};
$('#cfgreset').onclick=()=>{cfgDirty=false;syncCfg();toast('已还原本地未保存修改');};
$('#btnRefresh').onclick=async()=>{const r=await postJson('/api/refresh',{});toast(r.ok&&r.j&&r.j.ok?'已在设备上触发刷新':'请求失败',r.ok?'':'bad');};
$('#addacc').onsubmit=async e=>{e.preventDefault();const f=e.target;
 const key=f.key.value.trim();if(!key){toast('请填写 API Key','bad');return;}
 const r=await postForm('/api/acc/add',{provider:f.provider.value,label:f.label.value.trim(),key:key,region:f.region.value});
 if(r.ok&&r.j&&r.j.ok){f.key.value='';f.label.value='';toast('账号已添加，正在拉取额度');setTimeout(loadState,400);}
 else toast((r.j&&r.j.error)||'添加失败','bad');};
$('#addstk').onsubmit=async e=>{e.preventDefault();const f=e.target;const sym=f.sym.value.trim();if(!sym)return;
 const r=await postForm('/api/stk/add',{sym:sym});
 if(r.ok&&r.j&&r.j.ok){f.sym.value='';toast('已添加自选股');setTimeout(loadState,400);}else toast((r.j&&r.j.error)||'添加失败','bad');};
$('#ecoset').onclick=async()=>{const r=await postJson('/api/eco/state',{state:+$('#c_ecost').value});toast(r.ok&&r.j&&r.j.ok?'ECO 状态已切换':'切换失败',r.ok?'':'bad');setTimeout(loadState,500);};
// ---------------- terminal
let termOpened=false,termSince=0,termPollT=null;
const T={lines:[],r:0,c:0,w:100,h:30,dec:new TextDecoder('utf-8')};
function tBlank(){return new Array(T.w).fill(' ');}
function tReset(){T.lines=[tBlank()];T.r=0;T.c=0;}
tReset();
function tLine(y){while(T.lines.length<=y)T.lines.push(tBlank());return T.lines[y];}
function tPut(ch){if(T.c>=T.w){T.c=0;T.r++;}const L=tLine(T.r);L[T.c]=ch;T.c++;}
function tScroll(){while(T.r>=T.h){T.lines.shift();T.r--;}}
function tEraseLine(m){const L=tLine(T.r);if(m===2){L.fill(' ');}else if(m===1){for(let i=0;i<=T.c&&i<T.w;i++)L[i]=' ';}else{for(let i=T.c;i<T.w;i++)L[i]=' ';}}
function tCsi(p,f){const nums=p.replace(/^[?>=]/,'').split(';').map(x=>parseInt(x)||0);const n=nums[0]||1;
 if(f==='A')T.r=Math.max(0,T.r-n);
 else if(f==='B'){T.r+=n;}
 else if(f==='C')T.c=Math.min(T.w-1,T.c+n);
 else if(f==='D')T.c=Math.max(0,T.c-n);
 else if(f==='G')T.c=Math.max(0,Math.min(T.w-1,n-1));
 else if(f==='H'||f==='f'){T.r=Math.max(0,(nums[0]||1)-1);T.c=Math.max(0,(nums[1]||1)-1);}
 else if(f==='J'){const m=nums[0]||0;if(m===2||m===3){T.lines=[tBlank()];T.r=0;T.c=0;}else if(m===0){tEraseLine(0);T.lines.length=T.r+1;}else if(m===1){for(let y=0;y<T.r;y++)T.lines[y].fill(' ');tEraseLine(1);}}
 else if(f==='K')tEraseLine(nums[0]||0);
 else if(f==='P'){const L=tLine(T.r);const k=Math.min(n,T.w-T.c);L.splice(T.c,k);while(L.length<T.w)L.push(' ');}
 else if(f==='@'){const L=tLine(T.r);for(let i=0;i<n;i++)L.splice(T.c,0,' ');L.length=T.w;}
 else if(f==='X'){const L=tLine(T.r);for(let i=0;i<n&&T.c+i<T.w;i++)L[T.c+i]=' ';}
 else if(f==='L'){for(let i=0;i<n;i++)T.lines.splice(T.r,0,tBlank());}
 else if(f==='M'){T.lines.splice(T.r,n);}
 tScroll();}
function tFeed(s){let i=0;while(i<s.length){const ch=s[i];
 if(ch==='\x1b'){const nx=s[i+1];
  if(nx==='['){let j=i+2;while(j<s.length&&!/[A-Za-z@~]/.test(s[j]))j++;if(j>=s.length)break;tCsi(s.slice(i+2,j),s[j]);i=j+1;continue;}
  if(nx===']'){let j=i+2;while(j<s.length&&s[j]!=='\x07'&&!(s[j]==='\x1b'&&s[j+1]==='\\'))j++;if(j>=s.length)break;i=(s[j]==='\x1b')?j+2:j+1;continue;}
  if(nx==='('||nx===')'||nx==='*'||nx==='+'){i+=3;continue;}
  i+=2;continue;}
 if(ch==='\r')T.c=0;
 else if(ch==='\n'){T.r++;tScroll();}
 else if(ch==='\b'){if(T.c>0)T.c--;}
 else if(ch==='\t'){T.c=Math.min(T.w-1,(Math.floor(T.c/8)+1)*8);}
 else if(ch>=' '&&ch!=='\x7f')tPut(ch);
 i++;}
 while(T.lines.length>T.h+300){T.lines.shift();T.r=Math.max(0,T.r-1);}
}
function tRender(){const el=$('#term');if(!el)return;const out=[];for(let y=0;y<T.lines.length;y++)out.push(T.lines[y].join('').replace(/\s+$/,''));el.textContent=out.join('\n')+'\n';const box=$('#termbox');box.scrollTop=box.scrollHeight;}
function termOpen(){if(termOpened)return;termOpened=true;termSince=0;tReset();tRender();termPoll();$('#term').focus();}
function termClose(){termOpened=false;if(termPollT){clearTimeout(termPollT);termPollT=null;}}
async function termPoll(){if(!termOpened)return;
 try{const r=await fetch('/api/console/read?pin='+encodeURIComponent(PIN)+'&since='+termSince,{cache:'no-store'});
  if(r.ok){const seq=+(r.headers.get('X-Seq')||0);const rst=r.headers.get('X-Reset')==='1';const buf=new Uint8Array(await r.arrayBuffer());
   if(rst||seq<termSince){T.dec=new TextDecoder('utf-8');tReset();}
   termSince=seq;if(buf.length){tFeed(T.dec.decode(buf,{stream:true}));tRender();}
   const st=$('#tstat');if(st){const al=r.headers.get('X-Alive')==='1';st.textContent=al?'● 已连接 bash':'○ 会话已退出（输入将自动重启）';st.className='t-ok'+(al?'':' t-bad');}}
 }catch(e){}
 termPollT=setTimeout(termPoll,250);}
async function termSend(s){try{await fetch('/api/console/in?pin='+encodeURIComponent(PIN),{method:'POST',headers:{'Content-Type':'text/plain'},body:s});}catch(e){}}
const KEYMAP={Enter:'\r',Backspace:'\x7f',Tab:'\t',Escape:'\x1b',ArrowUp:'\x1b[A',ArrowDown:'\x1b[B',ArrowRight:'\x1b[C',ArrowLeft:'\x1b[D',Delete:'\x1b[3~',Home:'\x1b[H',End:'\x1b[F',PageUp:'\x1b[5~',PageDown:'\x1b[6~'};
$('#term').addEventListener('keydown',e=>{if(e.metaKey||e.altKey)return;let s='';
 if(e.ctrlKey){if(e.key.length===1){const c=e.key.toUpperCase().charCodeAt(0);if(c>=64&&c<=95)s=String.fromCharCode(c-64);}}
 else if(KEYMAP[e.key])s=KEYMAP[e.key];
 else if(e.key.length===1)s=e.key;
 if(s){e.preventDefault();termSend(s);}});
$('#cmdform').onsubmit=e=>{e.preventDefault();const v=$('#cmdline').value;if(v)termSend(v+'\r');$('#cmdline').value='';$('#term').focus();};
$('#termreset').onclick=async()=>{const r=await postJson('/api/console/reset',{});toast(r.ok&&r.j&&r.j.ok?'终端会话已重启':'重启失败',r.ok?'':'bad');termSince=0;T.dec=new TextDecoder('utf-8');tReset();tRender();};
// ---------------- tabs & boot
function showTab(n){curTab=n;$$('nav.tabs button').forEach(b=>b.classList.toggle('on',b.dataset.tab===n));$$('main section').forEach(s=>s.classList.toggle('on',s.id==='tab-'+n));if(n==='term'){termOpen();}else{termClose();}}
$$('nav.tabs button').forEach(b=>b.onclick=()=>showTab(b.dataset.tab));
loadState();setInterval(()=>{if(!document.hidden)loadState();},3000);
if(location.pathname.indexOf('/console')===0)showTab('term');
)JS";

static std::string appPage() {
  std::string h;
  h.reserve(30000);
  h += "<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1,viewport-fit=cover'>";
  h += "<meta name='theme-color' content='#0a131c'><title>MMX-Zero · CardputerZero 控制台</title><style>";
  h += APP_CSS;
  h += "</style></head><body>";
  h += "<header class='top'><div class='brand'><i>◆</i> MMX-Zero <span class='ver' id='ver'>v" MMX_VERSION "</span></div><div class='pills' id='pills'></div></header>";
  h += "<nav class='tabs'><button data-tab='overview' class='on'>概览</button><button data-tab='acc'>AI 额度</button><button data-tab='stk'>自选股</button><button data-tab='cfg'>应用设置</button><button data-tab='term'>终端 Console</button></nav>";
  h += "<main>";
  // ---- overview
  h += "<section id='tab-overview' class='on'><div class='card'><h3>设备状态 <span class='n'>CardputerZero · STA 联网（无需配网/热点）</span><span class='sp'></span><button class='btn pri' id='btnRefresh'>立即刷新额度与行情</button></h3>";
  h += "<div class='grid' id='ovstats'></div></div>";
  h += "<div class='card'><h3>设备屏幕控制 <span class='n'>点击后 CardputerZero 立即切到对应页面</span></h3><div class='screens' id='ovscreens'>";
  h += "<button class='btn' onclick=\"remote('home')\">首页</button><button class='btn' onclick=\"remote('imu')\">IMU 实时</button><button class='btn' onclick=\"remote('compass')\">指南针</button><button class='btn' onclick=\"remote('hud')\">HUD AR</button><button class='btn' onclick=\"remote('att')\">姿态仪</button><button class='btn' onclick=\"remote('cal')\">校准</button><button class='btn' onclick=\"remote('gest')\">体感</button><button class='btn' onclick=\"remote('eco')\">ECO</button><button class='btn' onclick=\"remote('sys')\">系统</button><button class='btn' onclick=\"remote('portal')\">门户页</button>";
  h += "</div></div>";
  h += "<div class='card'><h3>说明</h3><div class='muted'>CardputerZero 自带 WiFi 已接入局域网，本页面由设备直接提供（PIN 每次启动随机）。AI 额度、自选股、设置修改都会立即在设备上生效并保存到设备本地 config.json；API Key 仅保存在设备上。</div></div></section>";
  // ---- accounts
  h += "<section id='tab-acc'><div class='card'><h3>AI 账号额度 <span class='n' id='accCount'></span></h3><div id='acclist'></div>";
  h += "<form id='addacc' autocomplete='off'>"
       "<select name='provider'><option value='minimax'>MiniMax</option><option value='deepseek'>DeepSeek</option><option value='kimi'>Kimi</option><option value='siliconflow'>硅基流动</option><option value='openrouter'>OpenRouter</option><option value='doubao'>豆包方舟（仅保存 Key）</option></select>"
       "<select name='region'><option value='cn'>国内 cn</option><option value='global'>海外 global</option></select>"
       "<input name='label' placeholder='标签（可选）' maxlength='40'>"
       "<div class='keyrow'><input name='key' type='password' placeholder='API Key（必填）' autocomplete='new-password' spellcheck='false' required><button type='button' class='btn' onclick=\"var i=this.previousElementSibling;i.type=i.type==='password'?'text':'password'\">显示</button></div>"
       "<button type='submit' class='btn pri full'>添加账号</button></form>";
  h += "<div class='muted' id='accFull' style='display:none;margin-top:8px'>账号数量已达上限（8 个），请先删除不用的账号。</div></div></section>";
  // ---- stocks
  h += "<section id='tab-stk'><div class='card'><h3>自选股 <span class='n' id='stkCount'></span></h3><div id='stklist'></div>";
  h += "<form id='addstk' class='row' autocomplete='off' style='margin-top:8px'><input name='sym' placeholder='sh600519 / sz300750 / hk00700 / usAAPL' style='flex:1;min-width:180px' required><button type='submit' class='btn pri'>添加自选</button></form></div></section>";
  // ---- config
  h += "<section id='tab-cfg'><form id='cfgform'>";
  h += "<div class='card'><h3>外观</h3>";
  h += "<div class='tg'><div><div class='t'>主题</div><div class='d'>1 Aurora · 2 Ocean · 3 Amber · 4 Violet · 5 Mono · 6 Paper</div></div><div class='ctl'><select id='c_theme'><option value='1'>1 · Aurora</option><option value='2'>2 · Ocean</option><option value='3'>3 · Amber</option><option value='4'>4 · Violet</option><option value='5'>5 · Mono</option><option value='6'>6 · Paper</option></select></div></div>";
  h += "<div class='tg'><div><div class='t'>背光亮度</div><div class='d'>10–100%（ECO 节能时自动降到 45%）</div></div><div class='ctl'><div class='rng'><input type='range' id='c_bright' min='10' max='100' step='5'><span class='val' id='l_bright'></span></div></div></div>";
  h += "<div class='tg'><div><div class='t'>HUD 颜色</div><div class='d'>AR 航空 HUD 曲线颜色</div></div><div class='ctl'><select id='c_hud'><option value='0'>琥珀</option><option value='1'>绿色</option></select></div></div>";
  h += "</div>";
  h += "<div class='card'><h3>数据与网络</h3>";
  h += "<div class='tg'><div><div class='t'>轮询间隔（秒）</div><div class='d'>自动刷新 AI 额度与行情；失败后 15 秒重试</div></div><div class='ctl'><div class='rng'><input type='number' id='c_poll' min='15' max='3600' step='5'><span class='val' id='l_poll'></span></div></div></div>";
  h += "</div>";
  h += "<div class='card'><h3>IMU 与传感器 <span class='n' id='hwInfo'></span></h3>";
  h += "<div class='tg'><div><div class='t'>启用 IMU</div><div class='d'>关闭后传感器页面不采样</div></div><div class='ctl'><label class='sw'><input type='checkbox' id='c_imu'><span></span></label></div></div>";
  h += "<div class='tg'><div><div class='t'>摇一摇切换主题</div><div class='d'>加速度+陀螺双确认，仅首页生效</div></div><div class='ctl'><label class='sw'><input type='checkbox' id='c_shake'><span></span></label></div></div>";
  h += "<div class='tg'><div><div class='t'>摇一摇阈值（g）</div><div class='d'>1.2 灵敏 – 4.0 迟钝（默认 1.9）</div></div><div class='ctl'><div class='rng'><input type='range' id='c_shakeT' min='1.2' max='4.0' step='0.1'><span class='val' id='l_shakeT'></span></div></div></div>";
  h += "<div class='tg'><div><div class='t'>AR 画面旋转 180°</div><div class='d'>IMX219 倒置安装校正（CardputerZero 默认开启）</div></div><div class='ctl'><label class='sw'><input type='checkbox' id='c_camrot'><span></span></label></div></div>";
  h += "<div class='tg'><div><div class='t'>AR 画面水平镜像</div><div class='d'>左右翻转（一般关闭）</div></div><div class='ctl'><label class='sw'><input type='checkbox' id='c_cammir'><span></span></label></div></div>";
  h += "<div class='tg'><div><div class='t'>AR 视野（FOV）</div><div class='d'>广角=全画幅 1640x1232（最广，垂直略压缩）；自然=400 行；标准=等比不变形</div></div><div class='ctl'><select id='c_camfov'><option value='1'>广角 WIDE</option><option value='2'>自然 NAT</option><option value='0'>标准 STD</option></select></div></div>";
  h += "<div class='tg'><div><div class='t'>AR 影调主题</div><div class='d'>自然彩色 / 琥珀 HUD / 夜视 NVG / 冷蓝 LLLTV / 白热，HUD 配色随主题一起切换（设备上按 G 也可循环）</div></div><div class='ctl'><select id='c_camgrade'><option value='0'>自然 COLOR</option><option value='1'>琥珀 AMBER</option><option value='2'>夜视 NVG</option><option value='3'>冷蓝 LLLTV</option><option value='4'>白热 WHT</option></select></div></div>";
  h += "<div class='tg'><div><div class='t'>IMU 轴向</div><div class='d'>固定 -90°（CardputerZero BMI270 硬件贴装）</div></div><div class='ctl'><span class='val'>-90°</span></div></div>";
  h += "<div class='tg'><div><div class='t'>磁偏角（°）</div><div class='d'>东偏为正；广州约 -6.2（磁航向 → 真航向）</div></div><div class='ctl'><div class='rng'><input type='number' id='c_decl' min='-30' max='30' step='0.1'><span class='val' id='l_decl'></span></div></div></div>";
  h += "</div>";
  h += "<div class='card'><h3>ECO 与提示</h3>";
  h += "<div class='tg'><div><div class='t'>ECO 节能</div><div class='d'>空闲降亮度 / 背光熄灭；任意键唤醒</div></div><div class='ctl'><label class='sw'><input type='checkbox' id='c_eco'><span></span></label></div></div>";
  h += "<div class='tg'><div><div class='t'>自动熄屏空闲（秒）</div><div class='d'>15–3600 秒无操作后熄屏；按键/移动设备/打开 AR HUD 都不会熄屏</div></div><div class='ctl'><div class='rng'><input type='number' id='c_idle' min='15' max='3600' step='5'><span class='val' id='l_idle'></span></div></div></div>";
  h += "<div class='tg'><div><div class='t'>按键提示音</div><div class='d'>设备按键操作时蜂鸣反馈</div></div><div class='ctl'><label class='sw'><input type='checkbox' id='c_beep'><span></span></label></div></div>";
  h += "<div class='tg'><div><div class='t'>股价异动提醒</div><div class='d'>自选股涨跌幅超过阈值时提醒</div></div><div class='ctl'><label class='sw'><input type='checkbox' id='c_sbeep'><span></span></label></div></div>";
  h += "<div class='tg'><div><div class='t'>涨跌幅阈值（%）</div><div class='d'>0.5–20</div></div><div class='ctl'><div class='rng'><input type='number' id='c_salert' min='0.5' max='20' step='0.5'><span class='val' id='l_salert'></span></div></div></div>";
  h += "</div>";
  h += "<div class='card'><h3>设备屏幕控制</h3><div class='screens' id='cfg_screens'>";
  h += "<button type='button' class='btn' onclick=\"remote('home')\">首页</button><button type='button' class='btn' onclick=\"remote('imu')\">IMU 实时</button><button type='button' class='btn' onclick=\"remote('compass')\">指南针</button><button type='button' class='btn' onclick=\"remote('hud')\">HUD AR</button><button type='button' class='btn' onclick=\"remote('att')\">姿态仪</button><button type='button' class='btn' onclick=\"remote('cal')\">校准</button><button type='button' class='btn' onclick=\"remote('gest')\">体感</button><button type='button' class='btn' onclick=\"remote('eco')\">ECO</button><button type='button' class='btn' onclick=\"remote('sys')\">系统</button><button type='button' class='btn' onclick=\"remote('portal')\">门户页</button>";
  h += "</div></div>";
  h += "<div class='card'><h3>诊断</h3><div class='tg'><div><div class='t'>ECO 状态诊断</div><div class='d'>0 ACTIVE / 1 ECO / 2 DOZE / 3 HIB；按任意设备按键可唤醒</div></div><div class='ctl'><div class='rng'><select id='c_ecost'><option value='0'>0 ACTIVE</option><option value='1'>1 ECO</option><option value='2'>2 DOZE</option><option value='3'>3 HIB</option></select><button type='button' class='btn sm' id='ecoset'>应用</button></div></div></div></div>";
  h += "<div class='row' style='margin-bottom:18px'><button type='button' class='btn pri' id='cfgsave'>保存并应用设置</button><button type='button' class='btn' id='cfgreset'>还原</button></div>";
  h += "</form></section>";
  // ---- terminal
  h += "<section id='tab-term'><div class='card'><h3>CardputerZero 终端 <span class='n t-ok' id='tstat'>○ 准备中…</span><span class='sp'></span><button class='btn sm' id='termreset'>重启会话</button></h3>";
  h += "<div id='termbox'><pre id='term' tabindex='0' spellcheck='false'></pre></div>";
  h += "<form id='cmdform' class='row' style='margin-top:8px' autocomplete='off'><input id='cmdline' placeholder='手机输入命令后按回车发送（支持 Tab 补全 / 方向键 / Ctrl+C）' style='flex:1;min-width:180px'><button type='submit' class='btn'>发送</button></form>";
  h += "<div class='muted' style='margin-top:6px'>这是设备上 daxiong 用户的 bash 终端（PTY 100×30），点击黑色区域后可直接键入；命令与数据不离开局域网。</div></div></section>";
  h += "</main><div id='toast'></div><script>";
  h += APP_JS;
  h += "</script></body></html>";
  // inject PIN
  size_t p = h.find("__PIN__");
  if (p != std::string::npos) h.replace(p, 7, s_pin);
  return h;
}

// ================================================================ routing
static bool authOk(int fd, const HttpReq& rq, bool keep, bool* sent) {
  *sent = false;
  std::string pin = rq.header("x-pin");
  if (pin.empty()) pin = rq.param("pin");
  if (pinOk(pin)) return true;
  if (!pin.empty()) usleep(200000);   // slow down brute force
  sendErr(fd, 403, "PIN 错误（设备每次启动随机生成，请看设备「系统 → Web 门户」）", keep);
  *sent = true;
  return false;
}

static void route(int fd, const HttpReq& rq, bool keep) {
  const std::string& path = rq.path;
  const std::string& method = rq.method;

  // ---- pages
  if (method == "GET" && path == "/") {
    std::string pin = rq.param("pin");
    if (pinOk(pin)) { sendHttp(fd, 200, "text/html; charset=utf-8", appPage(), keep, "Referrer-Policy: no-referrer\r\n"); return; }
    sendHttp(fd, 200, "text/html; charset=utf-8", pinPage(pin.empty() ? "" : "PIN 不正确，请重新输入"), keep); return;
  }
  if (method == "GET" && path == "/console") {
    std::string pin = rq.param("pin");
    if (pinOk(pin)) { sendHttp(fd, 200, "text/html; charset=utf-8", appPage(), keep, "Referrer-Policy: no-referrer\r\n"); return; }
    sendHttp(fd, 200, "text/html; charset=utf-8", pinPage(""), keep); return;
  }
  if (method == "GET" && path == "/favicon.ico") { sendHttp(fd, 204, "", "", keep); return; }

  // ---- live console (raw byte stream)
  if (path == "/api/console/read" && method == "GET") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    unsigned long long since = strtoull(rq.param("since").c_str(), NULL, 10);
    std::string data; unsigned long long seq = 0; bool reset = false, alive = false;
    {
      std::lock_guard<std::mutex> lk(s_ptyMu);
      if (s_pty < 0 && s_ptyPid < 0) ptyEnsureLocked();   // start shell lazily on first use
      ptyDrainLocked();
      alive = s_pty >= 0;
      seq = s_ptySeq;
      unsigned long long bufStart = s_ptyBuf.empty() ? seq : seq - (unsigned long long)s_ptyBuf.size();
      if (since > seq) { reset = true; since = bufStart; }
      if (since < bufStart) { reset = true; since = bufStart; }
      if (since >= bufStart && since <= seq) data = s_ptyBuf.substr((size_t)(since - bufStart));
    }
    char eh[128];
    snprintf(eh, sizeof(eh), "X-Seq: %llu\r\nX-Reset: %d\r\nX-Alive: %d\r\n", seq, reset ? 1 : 0, alive ? 1 : 0);
    sendHttp(fd, 200, "application/octet-stream", data, keep, eh);
    return;
  }
  if (path == "/api/console/in" && method == "POST") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    if (rq.body.size() > 8192) { sendErr(fd, 413, "too long", keep); return; }
    bool ok;
    { std::lock_guard<std::mutex> lk(s_ptyMu); ok = ptyWriteLocked(rq.body); }
    if (ok) sendOk(fd, keep); else sendErr(fd, 500, "终端会话不可用", keep);
    return;
  }
  if (path == "/api/console/reset" && method == "POST") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    { std::lock_guard<std::mutex> lk(s_ptyMu); ptyCloseLocked(); s_ptyBuf.clear(); s_ptySeq = 0; ptyEnsureLocked(); }
    sendOk(fd, keep);
    return;
  }

  // ---- state & legacy status
  if (path == "/api/state" && method == "GET") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    cJSON* r = buildState();
    sendJson(fd, 200, r, keep);
    cJSON_Delete(r);
    return;
  }
  if (path == "/api/status" && method == "GET") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    StateSnap s = takeSnap();
    cJSON* r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "theme", s.cfg.theme);
    cJSON_AddBoolToObject(r, "eco", s.cfg.eco);
    cJSON_AddNumberToObject(r, "pollSec", s.cfg.pollSec);
    cJSON_AddStringToObject(r, "version", MMX_VERSION);
    cJSON_AddStringToObject(r, "ip", getLanIp().c_str());
    cJSON_AddBoolToObject(r, "wifiUp", wifiUp());
    cJSON_AddStringToObject(r, "ssid", wifiSsid().c_str());
    cJSON_AddNumberToObject(r, "accounts", (double)s.accCfg.size());
    cJSON_AddNumberToObject(r, "stocks", (double)s.stkCfg.size());
    cJSON_AddBoolToObject(r, "fetchFailing", g_fetchFailing);
    sendJson(fd, 200, r, keep);
    cJSON_Delete(r);
    return;
  }

  if (method != "POST") { sendErr(fd, 404, "not found", keep); return; }

  // ---- POST APIs / legacy forms
  auto redirectHome = [&]() {
    sendHttp(fd, 302, "text/plain; charset=utf-8", "", keep, "Location: /?pin=" + s_pin + "\r\n");
  };
  // ---- accounts
  if (path == "/api/acc/add" || path == "/add_acc") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    std::string prov = rq.param("provider"); if (prov.empty()) prov = "minimax";
    std::string label = cleanText(rq.param("label"), 60);
    std::string key = cleanKey(rq.param("key"));
    std::string region = rq.param("region"); if (region != "global") region = "cn";
    auto fail = [&](int code, const std::string& msg) {
      if (path == "/add_acc") sendHttp(fd, code, "text/plain; charset=utf-8", msg, keep); else sendErr(fd, code, msg, keep);
    };
    if (!isProvider(prov)) { fail(400, "不支持的 provider: " + prov); return; }
    if (key.empty()) { fail(400, "API Key 不能为空"); return; }
    {
      StateSnap s = takeSnap();
      if (s.accCfg.size() >= MAX_ACCOUNTS) { fail(409, "账号数量已达上限 8 个"); return; }
      for (auto& a : s.accCfg) if (a.provider == prov && a.key == key) { fail(409, "该 API Key 已存在"); return; }
    }
    PortalAction a; a.type = PA_ADD_ACC; a.acc.provider = prov; a.acc.label = label; a.acc.key = key; a.acc.region = region; a.acc.enabled = true;
    { std::lock_guard<std::mutex> lk(s_mu); s_queue.push_back(a); }
    fprintf(stderr, "portal: add account provider=%s label=%s\n", prov.c_str(), label.c_str());
    if (path == "/add_acc") redirectHome(); else sendOk(fd, keep);
    return;
  }
  if (path == "/api/acc/del" || path == "/del_acc") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    int idx = atoi(rq.param("idx").c_str());
    { StateSnap s = takeSnap(); if (idx < 0 || idx >= (int)s.accCfg.size()) { sendErr(fd, 404, "账号不存在", keep); return; } }
    PortalAction a; a.type = PA_DEL_ACC; a.idx = idx;
    { std::lock_guard<std::mutex> lk(s_mu); s_queue.push_back(a); }
    if (path == "/del_acc") redirectHome(); else sendOk(fd, keep);
    return;
  }
  if (path == "/api/acc/toggle") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    int idx = atoi(rq.param("idx").c_str());
    bool en; if (!parseBoolStr(rq.param("enabled"), en)) { sendErr(fd, 400, "enabled 参数无效", keep); return; }
    { StateSnap s = takeSnap(); if (idx < 0 || idx >= (int)s.accCfg.size()) { sendErr(fd, 404, "账号不存在", keep); return; } }
    PortalAction a; a.type = PA_ACC_TOGGLE; a.idx = idx; a.flag = en;
    { std::lock_guard<std::mutex> lk(s_mu); s_queue.push_back(a); }
    sendOk(fd, keep);
    return;
  }
  if (path == "/api/acc/update") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    int idx = atoi(rq.param("idx").c_str());
    { StateSnap s = takeSnap(); if (idx < 0 || idx >= (int)s.accCfg.size()) { sendErr(fd, 404, "账号不存在", keep); return; } }
    PortalAction a; a.type = PA_ACC_UPDATE; a.idx = idx;
    if (rq.hasParam("label")) a.val = cleanText(rq.param("label"), 60);
    if (rq.hasParam("enabled")) { bool en; if (parseBoolStr(rq.param("enabled"), en)) { a.flag = en; a.ival |= 1; } }
    { std::lock_guard<std::mutex> lk(s_mu); s_queue.push_back(a); }
    sendOk(fd, keep);
    return;
  }
  // ---- stocks
  if (path == "/api/stk/add" || path == "/add_stk") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    std::string sym = lowerStr(trimStr(rq.param("sym")));
    bool okSym = sym.size() >= 3 && sym.size() <= 12 && isalpha((unsigned char)sym[0]) && isalpha((unsigned char)sym[1]);
    for (char c : sym) if (!(isalnum((unsigned char)c) || c == '.')) okSym = false;
    auto fail = [&](int code, const std::string& msg) {
      if (path == "/add_stk") sendHttp(fd, code, "text/plain; charset=utf-8", msg, keep); else sendErr(fd, code, msg, keep);
    };
    if (!okSym) { fail(400, "股票代码格式无效（例：sh600519 / sz300750 / hk00700 / usAAPL）"); return; }
    { StateSnap s = takeSnap();
      if (s.stkCfg.size() >= MAX_STOCKS) { fail(409, "自选股已达上限 8 个"); return; }
      for (auto& x : s.stkCfg) if (lowerStr(x) == sym) { fail(409, "该自选股已存在"); return; } }
    PortalAction a; a.type = PA_ADD_STK; a.sym = sym;
    { std::lock_guard<std::mutex> lk(s_mu); s_queue.push_back(a); }
    if (path == "/add_stk") redirectHome(); else sendOk(fd, keep);
    return;
  }
  if (path == "/api/stk/del" || path == "/del_stk") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    int idx = atoi(rq.param("idx").c_str());
    { StateSnap s = takeSnap(); if (idx < 0 || idx >= (int)s.stkCfg.size()) { sendErr(fd, 404, "自选股不存在", keep); return; } }
    PortalAction a; a.type = PA_DEL_STK; a.idx = idx;
    { std::lock_guard<std::mutex> lk(s_mu); s_queue.push_back(a); }
    if (path == "/del_stk") redirectHome(); else sendOk(fd, keep);
    return;
  }
  // ---- refresh
  if (path == "/refresh" || path == "/api/refresh") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    g_fetchReq = true;
    if (path == "/refresh") redirectHome(); else sendOk(fd, keep);
    return;
  }
  // ---- config
  if (path == "/api/cfg") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    std::vector<PortalAction> acts;
    for (auto& rule : kCfgRules) {
      if (!rq.hasParam(rule.key)) continue;
      std::string raw = trimStr(rq.param(rule.key));
      if (raw.empty()) continue;
      PortalAction a; a.type = PA_CFG; a.key = rule.key;
      if (rule.type == 2) {
        bool b; if (!parseBoolStr(raw, b)) { sendErr(fd, 400, std::string("字段 ") + rule.key + " 需为 true/false", keep); return; }
        a.flag = b;
      } else {
        char* end = NULL; double d = strtod(raw.c_str(), &end);
        if (end == raw.c_str() || *end || !isfinite(d)) { sendErr(fd, 400, std::string("字段 ") + rule.key + " 不是数字", keep); return; }
        if (d < rule.lo || d > rule.hi) { char b[96]; snprintf(b, sizeof(b), "%s 超出范围 [%.4g, %.4g]", rule.key, rule.lo, rule.hi); sendErr(fd, 400, b, keep); return; }
        a.num = d;
      }
      acts.push_back(a);
    }
    if (acts.empty()) { sendErr(fd, 400, "没有可应用的设置项", keep); return; }
    { std::lock_guard<std::mutex> lk(s_mu); for (auto& a : acts) s_queue.push_back(a); }
    fprintf(stderr, "portal: cfg update (%zu fields)\n", acts.size());
    sendOk(fd, keep);
    return;
  }
  // ---- screen control
  if (path == "/api/screen") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    std::string t = lowerStr(trimStr(rq.param("target")));
    static const char* kOk[] = {"home","accounts","stocks","imu","compass","hud","att","cal","gest","eco","sys","portal","theme","cam"};
    bool ok = false; for (auto s : kOk) if (t == s) ok = true;
    if (!ok) { sendErr(fd, 400, "未知的页面目标", keep); return; }
    PortalAction a; a.type = PA_SCREEN; a.key = t;
    if (t == "cam") { bool on; if (!parseBoolStr(rq.param("on"), on)) { sendErr(fd, 400, "缺少 on 参数", keep); return; } a.flag = on; }
    { std::lock_guard<std::mutex> lk(s_mu); s_queue.push_back(a); }
    sendOk(fd, keep);
    return;
  }
  if (path == "/api/eco/state") {
    bool sent; if (!authOk(fd, rq, keep, &sent)) return;
    int st = atoi(rq.param("state").c_str());
    if (st < 0 || st > 3) { sendErr(fd, 400, "state 需为 0..3", keep); return; }
    PortalAction a; a.type = PA_ECO_STATE; a.ival = st;
    { std::lock_guard<std::mutex> lk(s_mu); s_queue.push_back(a); }
    sendOk(fd, keep);
    return;
  }
  sendErr(fd, 404, "not found", keep);
}

static void handleClient(int fd) {
  struct timeval tv = {6, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  std::string cbuf;
  for (int n = 0; n < 200; n++) {
    HttpReq rq; int err = 0;
    int rc = readHttp(fd, cbuf, rq, err);
    if (rc == 0) break;
    if (rc < 0) {
      if (err) { const char* msg = err == 400 ? "bad request" : err == 413 ? "payload too large" : "header too large"; sendHttp(fd, err, "text/plain; charset=utf-8", msg, false); }
      break;
    }
    // small access log for debugging (skip noisy console polling)
    if (!(rq.method == "GET" && (rq.path == "/api/console/read" || rq.path == "/api/state")))
      fprintf(stderr, "portal: %s %s (%zu hdr, %zu body)\n", rq.method.c_str(), rq.path.c_str(), rq.headers.size(), rq.body.size());
    bool keep = rq.keepAlive();
    route(fd, rq, keep);
    if (!keep) break;
  }
  close(fd);
}

static void connThread(int fd) {
  handleClient(fd);
  s_conns.fetch_sub(1);
}

static void serverLoop() {
  while (s_run.load()) {
    fd_set fds; FD_ZERO(&fds); FD_SET(s_srv, &fds);
    struct timeval tv = {0, 200000};
    int r = select(s_srv + 1, &fds, NULL, NULL, &tv);
    if (r <= 0) continue;
    struct sockaddr_in cl; socklen_t cln = sizeof(cl);
    int c = accept(s_srv, (struct sockaddr*)&cl, &cln);
    if (c < 0) continue;
    if (s_conns.load() >= 16) { close(c); continue; }
    s_conns.fetch_add(1);
    std::thread(connThread, c).detach();
  }
}

void portalInit(int port) {
  genPin();
  if (port < 0) return;   // PIN only (portal disabled)
  if (port > 0) s_port = port;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return;
  int one = 1; setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in a; memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons((uint16_t)s_port);
  if (bind(fd, (struct sockaddr*)&a, sizeof(a)) < 0 || listen(fd, 16) < 0) {
    fprintf(stderr, "portal: bind failed on port %d\n", s_port);
    close(fd); return;
  }
  s_srv = fd; s_run.store(true);
  std::thread(serverLoop).detach();
  fprintf(stderr, "portal: %s pin=%s\n", portalUrl().c_str(), s_pin.c_str());
}

// Main thread: apply queued web actions (config, accounts, screen switching, ECO).
void portalPoll() {
  std::vector<PortalAction> acts;
  { std::lock_guard<std::mutex> lk(s_mu); acts.swap(s_queue); }
  if (acts.empty()) return;
  bool changed = false;       // config changed -> saveConfig
  bool refetch = false;
  for (auto& a : acts) {
    switch (a.type) {
      case PA_ADD_ACC: {
        bool added = false;
        { std::lock_guard<std::mutex> lk(g_dataMu);
          bool dup = false;
          for (auto& x : g_cfg.accounts) if (x.provider == a.acc.provider && x.key == a.acc.key) dup = true;
          if (!dup && g_cfg.accounts.size() < MAX_ACCOUNTS) { g_cfg.accounts.push_back(a.acc); syncAccounts(); added = true; } }
        if (added) { changed = true; refetch = true; }
        break;
      }
      case PA_DEL_ACC: {
        bool del = false;
        { std::lock_guard<std::mutex> lk(g_dataMu);
          if (a.idx >= 0 && a.idx < (int)g_cfg.accounts.size()) {
            g_cfg.accounts.erase(g_cfg.accounts.begin() + a.idx);
            if (a.idx < (int)g_accSt.size()) g_accSt.erase(g_accSt.begin() + a.idx);
            del = true; refetch = true;
          } }
        if (del) { changed = true; }
        break;
      }
      case PA_ACC_TOGGLE: {
        bool toggled = false;
        { std::lock_guard<std::mutex> lk(g_dataMu);
          if (a.idx >= 0 && a.idx < (int)g_cfg.accounts.size()) { g_cfg.accounts[a.idx].enabled = a.flag; toggled = true; } }
        if (toggled) { changed = true; if (a.flag) refetch = true; }
        break;
      }
      case PA_ACC_UPDATE: {
        bool upd = false;
        { std::lock_guard<std::mutex> lk(g_dataMu);
          if (a.idx >= 0 && a.idx < (int)g_cfg.accounts.size()) {
            if (!a.val.empty()) g_cfg.accounts[a.idx].label = a.val;
            if (a.ival & 1) g_cfg.accounts[a.idx].enabled = a.flag;
            upd = true;
          } }
        if (upd) { changed = true; }
        break;
      }
      case PA_ADD_STK: {
        bool added = false;
        { std::lock_guard<std::mutex> lk(g_dataMu);
          if (a.sym.size() >= 3 && g_cfg.stocks.size() < MAX_STOCKS) {
            bool dup = false; for (auto& s : g_cfg.stocks) if (s == a.sym) dup = true;
            if (!dup) { g_cfg.stocks.push_back(a.sym); syncStocks(); added = true; }
          } }
        if (added) { changed = true; refetch = true; }
        break;
      }
      case PA_DEL_STK: {
        bool del = false;
        { std::lock_guard<std::mutex> lk(g_dataMu);
          if (a.idx >= 0 && a.idx < (int)g_cfg.stocks.size()) {
            g_cfg.stocks.erase(g_cfg.stocks.begin() + a.idx);
            if (a.idx < (int)g_stk.size()) g_stk.erase(g_stk.begin() + a.idx);
            del = true; refetch = true;
          } }
        if (del) { changed = true; }
        break;
      }
      case PA_CFG: {
        bool dirty = false;
        if (a.key == "theme") {
          int v = std::max(1, std::min(6, (int)lround(a.num)));
          if (g_cfg.theme != v) { g_cfg.theme = v; g_themeIdx = (v - 1) % 6; dirty = true; uiToast("Web 设置: 主题 " + std::to_string(v), 1600); }
        } else if (a.key == "pollSec") { int v = std::max(15, std::min(3600, (int)lround(a.num))); if (g_cfg.pollSec != v) { g_cfg.pollSec = v; dirty = true; } }
        else if (a.key == "brightness") { int v = std::max(10, std::min(100, (int)lround(a.num))); if (g_cfg.brightness != v) { g_cfg.brightness = v; ecoApplyBrightness(); dirty = true; } }
        else if (a.key == "eco") { if (g_cfg.eco != a.flag) { ecoSetEnabled(a.flag); dirty = true; } }
        else if (a.key == "imu") { if (g_cfg.imu != a.flag) { g_cfg.imu = a.flag; dirty = true; } }
        else if (a.key == "shakeEnabled") { if (g_cfg.shakeEnabled != a.flag) { g_cfg.shakeEnabled = a.flag; dirty = true; } }
        else if (a.key == "shakeThresh") { float v = std::max(1.2f, std::min(4.0f, (float)a.num)); if (g_cfg.shakeThresh != v) { g_cfg.shakeThresh = v; dirty = true; } }
        else if (a.key == "declination") { float v = std::max(-30.0f, std::min(30.0f, (float)a.num)); if (g_cfg.declination != v) { g_cfg.declination = v; dirty = true; } }
        else if (a.key == "hudColor") { int v = (int)lround(a.num) ? 1 : 0; if (g_cfg.hudColor != v) { g_cfg.hudColor = v; dirty = true; } }
        else if (a.key == "beep") { if (g_cfg.beep != a.flag) { g_cfg.beep = a.flag; dirty = true; } }
        else if (a.key == "stockBeep") { if (g_cfg.stockBeep != a.flag) { g_cfg.stockBeep = a.flag; dirty = true; } }
        else if (a.key == "stockAlertPct") { float v = std::max(0.5f, std::min(20.0f, (float)a.num)); if (g_cfg.stockAlertPct != v) { g_cfg.stockAlertPct = v; dirty = true; } }
        else if (a.key == "ecoIdleSec") { int v = std::max(15, std::min(3600, (int)lround(a.num))); if (g_cfg.ecoIdleSec != v) { g_cfg.ecoIdleSec = v; dirty = true; } }
        else if (a.key == "camRot180") { if (g_cfg.camRot180 != a.flag) { g_cfg.camRot180 = a.flag; dirty = true; } }
        else if (a.key == "camMirrorH") { if (g_cfg.camMirrorH != a.flag) { g_cfg.camMirrorH = a.flag; dirty = true; } }
        else if (a.key == "camFov") { int v = std::max(0, std::min(2, (int)lround(a.num))); if (g_cfg.camFov != v) { g_cfg.camFov = v; dirty = true; } }
        else if (a.key == "camGrade") { int v = std::max(0, std::min(4, (int)lround(a.num))); if (g_cfg.camGrade != v) { g_cfg.camGrade = v; dirty = true; } }
        if (dirty) changed = true;
        ecoNoteActivity();
        break;
      }
      case PA_SCREEN: {
        if (g_ecoBlank || g_ecoState != ECO_ACTIVE) ecoWake();
        ecoNoteActivity();
        if (a.key == "home") uiGotoScreen(UI_SCR_HOME);
        else if (a.key == "accounts") uiGotoScreen(UI_SCR_ACCOUNTS);
        else if (a.key == "stocks") uiGotoScreen(UI_SCR_STOCKS);
        else if (a.key == "imu") uiSetState(UI_SCR_IMU, UI_SUB_LIVE, 0);
        else if (a.key == "compass") uiSetState(UI_SCR_IMU, UI_SUB_COMPASS, 0);
        else if (a.key == "hud") uiSetState(UI_SCR_IMU, UI_SUB_HUD, 0);
        else if (a.key == "att") uiSetState(UI_SCR_IMU, UI_SUB_ATT, 0);
        else if (a.key == "cal") uiSetState(UI_SCR_IMU, UI_SUB_CAL, 0);
        else if (a.key == "gest") uiSetState(UI_SCR_IMU, UI_SUB_GEST, 0);
        else if (a.key == "eco") uiGotoScreen(UI_SCR_ECO);
        else if (a.key == "sys") uiGotoScreen(UI_SCR_SYS);
        else if (a.key == "portal") uiGotoScreen(UI_SCR_PORTAL);
        else if (a.key == "theme") uiGotoScreen(UI_SCR_THEME);
        else if (a.key == "cam") {
          if (camAvailable()) {
            if (a.flag != camEnabled()) camToggle();
            if (a.flag) { uiSetState(UI_SCR_IMU, UI_SUB_HUD, 0); }
            uiToast(a.flag ? "Web: 相机 AR 已开启" : "Web: 相机 AR 已关闭", 1400);
          }
        }
        break;
      }
      case PA_ECO_STATE: {
        if (a.ival == 0) { ecoWake(); ecoForceState(0); }
        else ecoForceState(a.ival);
        ecoNoteActivity();
        break;
      }
    }
  }
  if (changed) saveConfig();
  if (refetch) g_fetchReq = true;
}