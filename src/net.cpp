#include "net.h"
#include <dlfcn.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <chrono>

typedef void CURL;
struct curl_slist { char* data; struct curl_slist* next; };
typedef size_t (*wr_fn)(char*, size_t, size_t, void*);

// Stable libcurl ABI enums (see curl.h)
#define CO_URL 10002
#define CO_WRITEDATA 10001
#define CO_WRITEFUNCTION 20011
#define CO_USERAGENT 10018
#define CO_HTTPHEADER 10023
#define CO_TIMEOUT 13
#define CO_CONNECTTIMEOUT 78
#define CO_FOLLOWLOCATION 52
#define CO_NOSIGNAL 99
#define CO_HTTPGET 80
#define CI_RESPONSE_CODE 0x200002

static void* g_lib = NULL;
static bool g_tried = false;
static CURL* (*p_init)();
static int (*p_setopt)(CURL*, int, ...);
static int (*p_perform)(CURL*);
static int (*p_getinfo)(CURL*, int, ...);
static void (*p_cleanup)(CURL*);
static struct curl_slist* (*p_slist_append)(struct curl_slist*, const char*);
static void (*p_slist_free)(struct curl_slist*);

static bool loadCurl() {
  if (g_tried) return g_lib != NULL;
  g_tried = true;
  const char* names[] = {"libcurl.so.4", "libcurl.so", "libcurl.so.4.8.0"};
  for (auto n : names) { g_lib = dlopen(n, RTLD_NOW | RTLD_LOCAL); if (g_lib) break; }
  if (!g_lib) return false;
  p_init = (CURL* (*)())dlsym(g_lib, "curl_easy_init");
  p_setopt = (int (*)(CURL*, int, ...))dlsym(g_lib, "curl_easy_setopt");
  p_perform = (int (*)(CURL*))dlsym(g_lib, "curl_easy_perform");
  p_getinfo = (int (*)(CURL*, int, ...))dlsym(g_lib, "curl_easy_getinfo");
  p_cleanup = (void (*)(CURL*))dlsym(g_lib, "curl_easy_cleanup");
  p_slist_append = (struct curl_slist* (*)(struct curl_slist*, const char*))dlsym(g_lib, "curl_slist_append");
  p_slist_free = (void (*)(struct curl_slist*))dlsym(g_lib, "curl_slist_free_all");
  if (!p_init || !p_setopt || !p_perform || !p_getinfo || !p_cleanup || !p_slist_append || !p_slist_free) { g_lib = NULL; return false; }
  return true;
}

static size_t writeCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  std::string* s = (std::string*)userdata;
  size_t n = size * nmemb;
  if (s->size() + n > 1024 * 1024) return 0;
  s->append(ptr, n);
  return n;
}

static long long monoMs() {
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

bool httpGet(const std::string& url, const std::string& token, std::string& body, long& code, long& latencyMs, std::string& err) {
  body.clear(); code = 0; latencyMs = 0; err.clear();
  long long t0 = monoMs();
  if (loadCurl()) {
    CURL* c = p_init();
    if (!c) { err = "init failed"; return false; }
    struct curl_slist* hdrs = NULL;
    hdrs = p_slist_append(hdrs, "Accept: application/json");
    if (!token.empty()) {
      std::string h = "Authorization: Bearer " + token;
      hdrs = p_slist_append(hdrs, h.c_str());
    }
    p_setopt(c, CO_URL, url.c_str());
    p_setopt(c, CO_WRITEFUNCTION, writeCb);
    p_setopt(c, CO_WRITEDATA, &body);
    p_setopt(c, CO_HTTPHEADER, hdrs);
    p_setopt(c, CO_USERAGENT, "mmxzero/1.0 (CardputerZero)");
    p_setopt(c, CO_TIMEOUT, 12L);
    p_setopt(c, CO_CONNECTTIMEOUT, 6L);
    p_setopt(c, CO_FOLLOWLOCATION, 1L);
    p_setopt(c, CO_NOSIGNAL, 1L);
    p_setopt(c, CO_HTTPGET, 1L);
    int rc = p_perform(c);
    p_getinfo(c, CI_RESPONSE_CODE, &code);
    latencyMs = (long)(monoMs() - t0);
    p_cleanup(c);
    p_slist_free(hdrs);
    if (rc != 0) { char b[48]; snprintf(b, sizeof(b), "curl err %d", rc); err = b; if (code == 0) return false; }
    if (code >= 400) { char b[48]; snprintf(b, sizeof(b), "HTTP %ld", code); err = b; return false; }
    return true;
  }
  // Fallback: curl(1) via popen
  FILE* f = popen(("curl -sL --max-time 12 -H 'Accept: application/json' " + (token.empty() ? std::string("") : ("-H 'Authorization: Bearer " + token + "' ")) + "'" + url + "'").c_str(), "r");
  if (!f) { err = "curl unavailable"; return false; }
  char buf[4096]; size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) body.append(buf, n);
  int rc = pclose(f);
  latencyMs = (long)(monoMs() - t0);
  code = rc == 0 ? 200 : 0;
  if (rc != 0 || body.empty()) { err = "curl failed"; return false; }
  return true;
}

std::string urlEncode(const std::string& s) {
  std::string o;
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
    else { char b[4]; snprintf(b, sizeof(b), "%%%02X", c); o += b; }
  }
  return o;
}
void netShutdown() { if (g_lib) { dlclose(g_lib); g_lib = NULL; } g_tried = false; }