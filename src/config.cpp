#include "app.h"
#include "third_party/cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <algorithm>

Config g_cfg;
std::vector<AccState> g_accSt;
std::vector<StockQuote> g_stk;
std::mutex g_dataMu;
bool g_demo = false;
static long long s_bootMs = 0;

long long nowMs() {
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  if (!s_bootMs) s_bootMs = 1;
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
long long nowSec() { return (long long)time(NULL); }

std::string mmxHome() {
  const char* e = getenv("MMX_HOME");
  if (e && *e) return e;
  const char* h = getenv("HOME");
  if (h && *h) return std::string(h) + "/.config/mmxzero";
  return "/home/pi/.config/mmxzero";
}
static void mkdirp(const std::string& d) {
  std::string cur;
  for (size_t i = 0; i < d.size(); i++) {
    cur += d[i];
    if (d[i] == '/' && cur.size() > 1) mkdir(cur.c_str(), 0755);
  }
  mkdir(d.c_str(), 0755);
}
static std::string stripPrefix(const char* s) { return s ? s : ""; }

void stockFillBasics(StockQuote& q, const std::string& sym);
void stockClearQuote(StockQuote& q);

void syncStocks() {
  std::vector<StockQuote> ns;
  for (auto& sym : g_cfg.stocks) {
    StockQuote q; stockFillBasics(q, sym);
    for (auto& old : g_stk) if (strcasecmp(old.sym, sym.c_str()) == 0 && old.ok) { q = old; break; }
    ns.push_back(q);
  }
  g_stk = ns;
}
void syncAccounts() {
  std::vector<AccState> ns(g_cfg.accounts.size());
  for (size_t i = 0; i < g_cfg.accounts.size() && i < g_accSt.size(); i++) ns[i] = g_accSt[i];
  g_accSt = ns;
}

bool loadConfig() {
  g_cfg = Config();
  mkdirp(mmxHome());
  std::string path = mmxHome() + "/config.json";
  FILE* f = fopen(path.c_str(), "rb");
  cJSON* root = NULL;
  if (f) {
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n > 0 && n < 4 * 1024 * 1024) {
      std::string buf(n, 0); fread(&buf[0], 1, n, f);
      root = cJSON_Parse(buf.c_str());
    }
    fclose(f);
  }
  if (root) {
    cJSON* v;
    if ((v = cJSON_GetObjectItem(root, "pollSec")) && cJSON_IsNumber(v)) g_cfg.pollSec = std::max(15, std::min(3600, v->valueint));
    if ((v = cJSON_GetObjectItem(root, "theme")) && cJSON_IsNumber(v)) g_cfg.theme = std::max(1, std::min(6, v->valueint));
    if ((v = cJSON_GetObjectItem(root, "imu")) && cJSON_IsBool(v)) g_cfg.imu = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItem(root, "shakeEnabled")) && cJSON_IsBool(v)) g_cfg.shakeEnabled = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItem(root, "eco")) && cJSON_IsBool(v)) g_cfg.eco = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItem(root, "beep")) && cJSON_IsBool(v)) g_cfg.beep = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItem(root, "stockBeep")) && cJSON_IsBool(v)) g_cfg.stockBeep = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItem(root, "stockAlertPct")) && cJSON_IsNumber(v)) g_cfg.stockAlertPct = (float)v->valuedouble;
    if ((v = cJSON_GetObjectItem(root, "declination")) && cJSON_IsNumber(v)) g_cfg.declination = (float)v->valuedouble;
    if ((v = cJSON_GetObjectItem(root, "shakeThresh")) && cJSON_IsNumber(v)) g_cfg.shakeThresh = (float)v->valuedouble;
    if ((v = cJSON_GetObjectItem(root, "hudColor")) && cJSON_IsNumber(v)) g_cfg.hudColor = v->valueint;
    g_cfg.imuMount = 1;   // CardputerZero BMI270 is soldered at -90 deg; ignore any stale saved value
    if ((v = cJSON_GetObjectItem(root, "ecoIdleSec")) && cJSON_IsNumber(v)) g_cfg.ecoIdleSec = std::max(15, std::min(3600, v->valueint));
    if ((v = cJSON_GetObjectItem(root, "camRot180")) && cJSON_IsBool(v)) g_cfg.camRot180 = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItem(root, "camMirrorH")) && cJSON_IsBool(v)) g_cfg.camMirrorH = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItem(root, "camFov")) && cJSON_IsNumber(v)) g_cfg.camFov = std::max(0, std::min(2, v->valueint));
    if ((v = cJSON_GetObjectItem(root, "camGrade")) && cJSON_IsNumber(v)) g_cfg.camGrade = std::max(0, std::min(4, v->valueint));
    if ((v = cJSON_GetObjectItem(root, "brightness")) && cJSON_IsNumber(v)) g_cfg.brightness = std::max(10, std::min(100, v->valueint));
    if ((v = cJSON_GetObjectItem(root, "accounts")) && cJSON_IsArray(v)) {
      cJSON* a; cJSON_ArrayForEach(a, v) {
        if (g_cfg.accounts.size() >= MAX_ACCOUNTS) break;
        AccountCfg ac;
        const char* s;
        if ((s = (cJSON_GetObjectItem(a, "provider") ? cJSON_GetObjectItem(a, "provider")->valuestring : NULL))) ac.provider = s;
        if ((s = (cJSON_GetObjectItem(a, "label") ? cJSON_GetObjectItem(a, "label")->valuestring : NULL))) ac.label = s;
        if ((s = (cJSON_GetObjectItem(a, "key") ? cJSON_GetObjectItem(a, "key")->valuestring : NULL))) ac.key = s;
        if ((s = (cJSON_GetObjectItem(a, "region") ? cJSON_GetObjectItem(a, "region")->valuestring : NULL))) ac.region = s;
        if (ac.region.empty()) ac.region = "cn";
        cJSON* en = cJSON_GetObjectItem(a, "enabled");
        if (en && cJSON_IsBool(en)) ac.enabled = cJSON_IsTrue(en);
        if (!ac.provider.empty() && !ac.key.empty()) g_cfg.accounts.push_back(ac);
      }
    }
    if ((v = cJSON_GetObjectItem(root, "stocks")) && cJSON_IsArray(v)) {
      cJSON* a; cJSON_ArrayForEach(a, v) {
        if (g_cfg.stocks.size() >= MAX_STOCKS) break;
        if (cJSON_IsString(a) && a->valuestring && *a->valuestring) g_cfg.stocks.push_back(a->valuestring);
      }
    }
    cJSON_Delete(root);
  }
  if (g_cfg.stocks.empty()) {
    g_cfg.stocks = {"sh600519", "sz300750", "hk00700", "usAAPL"};
  }
  syncStocks();
  syncAccounts();
  return root != NULL;
}

void saveConfig() {
  mkdirp(mmxHome());
  cJSON* root = cJSON_CreateObject();
  cJSON_AddNumberToObject(root, "pollSec", g_cfg.pollSec);
  cJSON_AddNumberToObject(root, "theme", g_cfg.theme);
  cJSON_AddBoolToObject(root, "imu", g_cfg.imu);
  cJSON_AddBoolToObject(root, "shakeEnabled", g_cfg.shakeEnabled);
  cJSON_AddBoolToObject(root, "eco", g_cfg.eco);
  cJSON_AddBoolToObject(root, "beep", g_cfg.beep);
  cJSON_AddBoolToObject(root, "stockBeep", g_cfg.stockBeep);
  cJSON_AddNumberToObject(root, "stockAlertPct", g_cfg.stockAlertPct);
  cJSON_AddNumberToObject(root, "declination", g_cfg.declination);
  cJSON_AddNumberToObject(root, "shakeThresh", g_cfg.shakeThresh);
  cJSON_AddNumberToObject(root, "hudColor", g_cfg.hudColor);
  cJSON_AddNumberToObject(root, "imuMount", 1);
  cJSON_AddNumberToObject(root, "ecoIdleSec", g_cfg.ecoIdleSec);
  cJSON_AddBoolToObject(root, "camRot180", g_cfg.camRot180);
  cJSON_AddBoolToObject(root, "camMirrorH", g_cfg.camMirrorH);
  cJSON_AddNumberToObject(root, "camFov", g_cfg.camFov);
  cJSON_AddNumberToObject(root, "camGrade", g_cfg.camGrade);
  cJSON_AddNumberToObject(root, "brightness", g_cfg.brightness);
  cJSON* acc = cJSON_AddArrayToObject(root, "accounts");
  for (auto& a : g_cfg.accounts) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "provider", a.provider.c_str());
    cJSON_AddStringToObject(o, "label", a.label.c_str());
    cJSON_AddStringToObject(o, "key", a.key.c_str());
    cJSON_AddStringToObject(o, "region", a.region.c_str());
    cJSON_AddBoolToObject(o, "enabled", a.enabled);
    cJSON_AddItemToArray(acc, o);
  }
  cJSON* st = cJSON_AddArrayToObject(root, "stocks");
  for (auto& s : g_cfg.stocks) cJSON_AddItemToArray(st, cJSON_CreateString(s.c_str()));
  char* s = cJSON_Print(root);
  std::string path = mmxHome() + "/config.json";
  std::string tmp = path + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (f) {
    fwrite(s, 1, strlen(s), f); fclose(f);
    chmod(tmp.c_str(), 0600);
    rename(tmp.c_str(), path.c_str());
  }
  free(s);
  cJSON_Delete(root);
}