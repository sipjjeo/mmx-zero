// Account quota providers + Tencent stock quotes (native port of StickS3 v0.5.1)
#include "app.h"
#include "net.h"
#include "third_party/cJSON.h"
#include "gbk_table.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <strings.h>
#include <algorithm>

// ---------------------------------------------------------------- helpers
static double jnum(cJSON* o, const char* k, bool* has = NULL) {
  if (has) *has = false;
  if (!o) return -1;
  cJSON* v = cJSON_GetObjectItem(o, k);
  if (!v || cJSON_IsNull(v) || cJSON_IsBool(v)) return -1;
  if (cJSON_IsString(v)) {
    const char* s = v->valuestring; if (!s || !*s) return -1;
    char* endp = NULL; double d = strtod(s, &endp);
    if (endp == s) return -1;
    if (has) *has = true; return d;
  }
  if (cJSON_IsNumber(v)) { if (has) *has = true; return v->valuedouble; }
  return -1;
}
static double parsePct(cJSON* o, const char* k) {
  if (!o) return NAN;
  cJSON* v = cJSON_GetObjectItem(o, k);
  if (!v || cJSON_IsNull(v) || cJSON_IsBool(v)) return NAN;
  if (cJSON_IsString(v)) {
    std::string s = v->valuestring ? v->valuestring : "";
    while (!s.empty() && (isspace((unsigned char)s.front()) || s.front() == '%')) s.erase(s.begin());
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    if (s.empty()) return NAN;
    char* endp = NULL; double d = strtod(s.c_str(), &endp);
    if (endp == s.c_str()) return NAN;
    return d;
  }
  return v->valuedouble;
}
static int jint(cJSON* o, const char* k, int def) {
  if (!o) return def;
  cJSON* v = cJSON_GetObjectItem(o, k);
  if (!v) return def;
  if (cJSON_IsNumber(v)) return (int)v->valuedouble;
  if (cJSON_IsString(v)) return atoi(v->valuestring);
  return def;
}
static long long jll(cJSON* o, const char* k, long long def) {
  if (!o) return def;
  cJSON* v = cJSON_GetObjectItem(o, k);
  if (!v) return def;
  if (cJSON_IsNumber(v)) return (long long)v->valuedouble;
  if (cJSON_IsString(v)) return atoll(v->valuestring);
  return def;
}
static void copyC(char* dst, size_t n, const char* src) {
  if (!dst || !n) return;
  if (!src) { dst[0] = 0; return; }
  snprintf(dst, n, "%s", src);
}
static cJSON* getObj(cJSON* o, const char* k) { return o ? cJSON_GetObjectItem(o, k) : NULL; }
static cJSON* getObjCase(cJSON* o, const char* a, const char* b, const char* c = NULL) {
  cJSON* v = getObj(o, a); if (v) return v;
  v = getObj(o, b); if (v) return v;
  return c ? getObj(o, c) : NULL;
}

bool providerIsUnsupported(const std::string& p) { return p == "doubao"; }
std::string maskKey(const std::string& k) {
  if (k.size() <= 10) return "••••";
  return k.substr(0, 5) + "••••" + k.substr(k.size() - 4);
}

// ---------------------------------------------------------------- MiniMax
static cJSON* pickModelEntry(cJSON* doc) {
  cJSON* arr = getObj(doc, "model_remains");
  if (!arr || !cJSON_IsArray(arr)) return NULL;
  cJSON* first = NULL;
  cJSON* e; cJSON_ArrayForEach(e, arr) {
    cJSON* nm = getObj(e, "model_name");
    if (nm && cJSON_IsString(nm) && strcmp(nm->valuestring, "general") == 0) return e;
    if (!first) first = e;
  }
  return first;
}
static bool minimaxCheckBase(cJSON* doc, std::string& err) {
  cJSON* br = getObj(doc, "base_resp");
  if (br) {
    int code = jint(br, "status_code", 0);
    if (code != 0) {
      cJSON* m = getObj(br, "status_msg");
      char b[80]; snprintf(b, sizeof(b), "code %d %s", code, m && m->valuestring ? m->valuestring : "error");
      err = b; return false;
    }
  }
  return true;
}
static void mkWin(WindowState& w, int status, double used, double limit, long long resetAt, long long winMs) {
  if (!(limit > 0)) limit = 100.0;
  w.status = status;
  w.usedPct = isnan(used) ? 0.0 : used;
  w.limitPct = limit;
  w.resetAt = resetAt;
  w.windowMs = winMs;
  w.unknown = isnan(used) || resetAt == 0;
}
static bool parsePct(cJSON* doc, AccState& ns) {
  cJSON* e = pickModelEntry(doc); if (!e) return false;
  double u5 = parsePct(e, "current_interval_used_percent"), l5 = parsePct(e, "current_interval_total_percent");
  int st5 = jint(e, "current_interval_status", 1);
  long long r5 = jll(e, "end_time", 0);
  double uw = parsePct(e, "current_weekly_used_percent"), lw = parsePct(e, "current_weekly_total_percent");
  int stw = jint(e, "current_weekly_status", 1);
  long long rw = jll(e, "weekly_end_time", 0);
  if (isnan(u5) && isnan(uw)) return false;
  ns.kind = ACC_WINDOW;
  mkWin(ns.w5, st5, u5, l5, r5, 5LL * 3600 * 1000);
  mkWin(ns.wk, stw, uw, lw, rw, 7LL * 86400 * 1000);
  copyC(ns.source, sizeof(ns.source), "remains_percent");
  return true;
}
static void legacyUsed(cJSON* e, const char* prefix, double& used, double& limit, bool& unknown) {
  char k[48];
  snprintf(k, sizeof(k), "%s_remaining_percent", prefix); double rem = parsePct(e, k);
  snprintf(k, sizeof(k), "%s_total_count", prefix); double total = jnum(e, k);
  snprintf(k, sizeof(k), "%s_usage_count", prefix);
  bool hasRaw = getObj(e, k) != NULL; double raw = jnum(e, k);
  used = 0; limit = 100; unknown = true;
  if (!isnan(rem)) {
    if (total > 0 && hasRaw && raw >= 0 && raw <= total) {
      double asRem = raw / total * 100.0, asUsed = (total - raw) / total * 100.0;
      if (fabs(asRem - rem) <= 1.0 || fabs(asUsed - rem) <= 1.0) {
        double remaining = (fabs(asUsed - rem) < fabs(asRem - rem)) ? (total - raw) : raw;
        used = (total - remaining) / total * 100.0; limit = 100; unknown = false; return;
      }
    }
    used = 100.0 - rem; if (used < 0) used = 0; unknown = false; return;
  }
  if (total > 0 && hasRaw && raw >= 0 && raw <= total) { used = (total - raw) / total * 100.0; unknown = false; }
}
static bool parseLegacy(cJSON* doc, AccState& ns) {
  cJSON* e = pickModelEntry(doc); if (!e) return false;
  int st5 = jint(e, "current_interval_status", 1), stw = jint(e, "current_weekly_status", 1);
  double u5, l5, uw, lw; bool un5, unw;
  legacyUsed(e, "current_interval", u5, l5, un5);
  legacyUsed(e, "current_weekly", uw, lw, unw);
  if (st5 == 3) un5 = false;
  if (stw == 3) unw = false;
  long long r5 = jll(e, "end_time", 0), rw = jll(e, "weekly_end_time", 0);
  long long nowm = (long long)time(NULL) * 1000;
  if (r5 == 0) { long long rt = jll(e, "remains_time", 0); if (rt > 0) r5 = nowm + rt; }
  if (rw == 0) { long long rt = jll(e, "weekly_remains_time", 0); if (rt > 0) rw = nowm + rt; }
  if (un5 && unw) return false;
  ns.kind = ACC_WINDOW;
  mkWin(ns.w5, st5, un5 ? NAN : u5, l5, r5, 5LL * 3600 * 1000);
  mkWin(ns.wk, stw, unw ? NAN : uw, lw, rw, 7LL * 86400 * 1000);
  copyC(ns.source, sizeof(ns.source), "remains");
  return true;
}
static bool parseMinimaxBalance(cJSON* doc, AccState& ns) {
  cJSON* roots[2] = {doc, getObj(doc, "data")};
  bool found = false;
  double avail = -1, cash = -1, voucher = -1, credit = -1;
  for (int i = 0; i < 2; i++) {
    cJSON* r = roots[i]; if (!r) continue;
    if (avail < 0) avail = jnum(r, "available_amount"); if (avail < 0) avail = jnum(r, "availableAmount");
    if (cash < 0) cash = jnum(r, "cash_balance"); if (cash < 0) cash = jnum(r, "cashBalance");
    if (voucher < 0) voucher = jnum(r, "voucher_balance"); if (voucher < 0) voucher = jnum(r, "voucherBalance");
    if (credit < 0) credit = jnum(r, "credit_balance"); if (credit < 0) credit = jnum(r, "creditBalance");
  }
  if (avail >= 0 || cash >= 0 || voucher >= 0 || credit >= 0) found = true;
  if (!found) return false;
  ns.kind = ACC_BALANCE;
  ns.balance = (avail >= 0) ? avail : (credit >= 0 ? credit : (cash + (voucher > 0 ? voucher : 0)));
  if (ns.balance < 0) ns.balance = 0;
  ns.granted = voucher; ns.toppedUp = cash;
  ns.available = ns.balance > 0.0001;
  copyC(ns.currency, sizeof(ns.currency), "CNY");
  copyC(ns.source, sizeof(ns.source), "query_balance");
  copyC(ns.note, sizeof(ns.note), "按量计费");
  return true;
}

static cJSON* parseJson(std::string& body, std::string& err) {
  cJSON* d = cJSON_Parse(body.c_str());
  if (!d) err = "bad json";
  return d;
}

static bool fetchMinimax(const AccountCfg& a, AccState& ns, std::string& err) {
  bool payg = a.key.rfind("sk-api-", 0) == 0;
  std::string bases[2]; int nb = 0;
  if (a.region == "global") bases[nb++] = "https://api.minimax.io";
  else { bases[nb++] = "https://api.minimax.cn"; bases[nb++] = "https://api.minimaxi.com"; }
  std::string lastErr = "no endpoint";
  for (int bi = 0; bi < nb; bi++) {
    long code = 0, lat = 0; std::string body, e;
    if (payg) {
      if (!httpGet(bases[bi] + "/account/query_balance", a.key, body, code, lat, e)) { lastErr = e; continue; }
      cJSON* doc = parseJson(body, e); if (!doc) { lastErr = e; continue; }
      if (!minimaxCheckBase(doc, e)) { lastErr = e; cJSON_Delete(doc); continue; }
      bool ok = parseMinimaxBalance(doc, ns); cJSON_Delete(doc);
      if (ok) { ns.latencyMs = lat; return true; }
      lastErr = "balance payload";
    } else {
      if (httpGet(bases[bi] + "/backend/account/token_plan/remains_percent", a.key, body, code, lat, e)) {
        cJSON* doc = parseJson(body, e);
        if (doc) {
          if (minimaxCheckBase(doc, e)) {
            bool ok = parsePct(doc, ns); cJSON_Delete(doc);
            if (ok) { ns.latencyMs = lat; return true; }
            lastErr = "percent payload";
          } else { lastErr = e; cJSON_Delete(doc); }
        } else lastErr = e;
      } else lastErr = e;
      if (httpGet(bases[bi] + "/v1/token_plan/remains", a.key, body, code, lat, e)) {
        cJSON* doc = parseJson(body, e);
        if (doc) {
          if (minimaxCheckBase(doc, e)) {
            bool ok = parseLegacy(doc, ns); cJSON_Delete(doc);
            if (ok) { ns.latencyMs = lat; return true; }
            lastErr = "legacy payload";
          } else { lastErr = e; cJSON_Delete(doc); }
        } else lastErr = e;
      } else lastErr = e;
    }
  }
  err = lastErr; return false;
}

static bool fetchDeepseek(const AccountCfg& a, AccState& ns, std::string& err) {
  long code = 0, lat = 0; std::string body, e;
  if (!httpGet("https://api.deepseek.com/user/balance", a.key, body, code, lat, e)) { err = e; return false; }
  cJSON* doc = parseJson(body, e); if (!doc) { err = e; return false; }
  cJSON* arr = getObj(doc, "balance_infos"); cJSON* pick = NULL;
  if (arr && cJSON_IsArray(arr)) {
    cJSON* b; cJSON_ArrayForEach(b, arr) {
      if (!pick) pick = b;
      cJSON* cur = getObj(b, "currency");
      if (cur && cur->valuestring && strcmp(cur->valuestring, "CNY") == 0) { pick = b; break; }
    }
  }
  if (!pick) { err = "bad payload"; cJSON_Delete(doc); return false; }
  ns.kind = ACC_BALANCE;
  ns.balance = jnum(pick, "total_balance"); if (ns.balance < 0) ns.balance = 0;
  ns.granted = jnum(pick, "granted_balance"); ns.toppedUp = jnum(pick, "topped_up_balance");
  cJSON* cur = getObj(pick, "currency"); copyC(ns.currency, sizeof(ns.currency), cur && cur->valuestring ? cur->valuestring : "CNY");
  cJSON* av = getObj(doc, "is_available"); ns.available = av ? cJSON_IsTrue(av) : true;
  copyC(ns.source, sizeof(ns.source), "balance");
  ns.latencyMs = lat; cJSON_Delete(doc); return true;
}
static bool fetchKimi(const AccountCfg& a, AccState& ns, std::string& err) {
  std::string url = (a.region == "global") ? "https://api.moonshot.ai/v1/users/me/balance" : "https://api.moonshot.cn/v1/users/me/balance";
  long code = 0, lat = 0; std::string body, e;
  if (!httpGet(url, a.key, body, code, lat, e)) { err = e; return false; }
  cJSON* doc = parseJson(body, e); if (!doc) { err = e; return false; }
  cJSON* c = getObj(doc, "code");
  if (c && cJSON_IsNumber(c) && (int)c->valuedouble != 0) { char b[40]; snprintf(b, sizeof(b), "code %d", (int)c->valuedouble); err = b; cJSON_Delete(doc); return false; }
  cJSON* st = getObj(doc, "status");
  if (st && cJSON_IsBool(st) && !cJSON_IsTrue(st)) { err = "status=false"; cJSON_Delete(doc); return false; }
  cJSON* data = getObj(doc, "data");
  if (!data) { err = "bad payload"; cJSON_Delete(doc); return false; }
  double avail = jnum(data, "available_balance"); if (avail < 0) avail = jnum(data, "total_balance");
  if (avail < 0) { err = "bad payload"; cJSON_Delete(doc); return false; }
  ns.kind = ACC_BALANCE; ns.balance = avail;
  ns.granted = jnum(data, "voucher_balance"); ns.toppedUp = jnum(data, "cash_balance");
  copyC(ns.currency, sizeof(ns.currency), a.region == "global" ? "USD" : "CNY");
  ns.available = avail > 0; copyC(ns.source, sizeof(ns.source), "balance");
  ns.latencyMs = lat; cJSON_Delete(doc); return true;
}
static bool fetchSiliconflow(const AccountCfg& a, AccState& ns, std::string& err) {
  long code = 0, lat = 0; std::string body, e;
  if (!httpGet("https://api.siliconflow.cn/v1/user/info", a.key, body, code, lat, e)) { err = e; return false; }
  cJSON* doc = parseJson(body, e); if (!doc) { err = e; return false; }
  cJSON* c = getObj(doc, "code");
  if (c && cJSON_IsNumber(c) && (int)c->valuedouble != 20000) {
    cJSON* m = getObj(doc, "message");
    char b[80]; snprintf(b, sizeof(b), "code %d %s", (int)c->valuedouble, m && m->valuestring ? m->valuestring : "");
    err = b; cJSON_Delete(doc); return false;
  }
  cJSON* data = getObj(doc, "data");
  if (!data) { err = "bad payload"; cJSON_Delete(doc); return false; }
  double total = jnum(data, "totalBalance"); if (total < 0) total = jnum(data, "balance");
  if (total < 0) { err = "bad payload"; cJSON_Delete(doc); return false; }
  ns.kind = ACC_BALANCE; ns.balance = total; ns.toppedUp = jnum(data, "chargeBalance"); ns.granted = -1;
  copyC(ns.currency, sizeof(ns.currency), "CNY"); ns.available = total > 0;
  copyC(ns.source, sizeof(ns.source), "balance"); ns.latencyMs = lat; cJSON_Delete(doc); return true;
}
static bool fetchOpenrouter(const AccountCfg& a, AccState& ns, std::string& err) {
  long code = 0, lat = 0; std::string body, e;
  if (!httpGet("https://openrouter.ai/api/v1/credits", a.key, body, code, lat, e)) { err = e; return false; }
  cJSON* doc = parseJson(body, e); if (!doc) { err = e; return false; }
  cJSON* data = getObj(doc, "data");
  if (!data) { err = "bad payload"; cJSON_Delete(doc); return false; }
  double total = jnum(data, "total_credits"), usage = jnum(data, "total_usage");
  if (total < 0) { err = "bad payload"; cJSON_Delete(doc); return false; }
  if (usage < 0) usage = 0;
  ns.kind = ACC_BALANCE; ns.balance = total - usage; if (ns.balance < 0) ns.balance = 0;
  ns.granted = -1; ns.toppedUp = total; copyC(ns.currency, sizeof(ns.currency), "USD");
  ns.available = ns.balance > 0; copyC(ns.source, sizeof(ns.source), "credits");
  copyC(ns.note, sizeof(ns.note), "Credit"); ns.latencyMs = lat; cJSON_Delete(doc); return true;
}

static bool fetchOne(const AccountCfg& a, AccState& ns, std::string& err) {
  if (providerIsUnsupported(a.provider)) {
    ns.kind = ACC_UNSUPPORTED; ns.available = true;
    copyC(ns.note, sizeof(ns.note), "key 已保存 · 无公开查询接口");
    return true;
  }
  if (a.provider == "minimax") return fetchMinimax(a, ns, err);
  if (a.provider == "deepseek") return fetchDeepseek(a, ns, err);
  if (a.provider == "kimi") return fetchKimi(a, ns, err);
  if (a.provider == "siliconflow") return fetchSiliconflow(a, ns, err);
  if (a.provider == "openrouter") return fetchOpenrouter(a, ns, err);
  err = "unknown provider"; return false;
}

void accountsFetchAll(bool force) {
  (void)force;
  // snapshot config/state under the data lock (the web portal mutates them from the main thread)
  std::vector<AccountCfg> accs; std::vector<AccState> sts;
  { std::lock_guard<std::mutex> lk(g_dataMu); accs = g_cfg.accounts; sts = g_accSt; }
  size_t n = accs.size();
  for (size_t i = 0; i < n; i++) {
    AccountCfg a = accs[i];
    if (!a.enabled) continue;
    AccState ns = (i < sts.size()) ? sts[i] : AccState();
    ns.err[0] = 0;
    std::string err;
    AccState fresh;
    fresh.ok = true;
    bool ok = fetchOne(a, fresh, err);
    if (ok) {
      fresh.ntrend = std::min(ns.ntrend + 1, 24);
      for (int k = 0; k < fresh.ntrend - 1; k++) fresh.trend[k] = ns.trend[k];
      fresh.trend[fresh.ntrend - 1] = (fresh.kind == ACC_BALANCE) ? (float)fresh.balance : (float)(fresh.w5.usedPct);
      fresh.fetchedAt = nowSec(); fresh.stale = false;
      // keep previous trend if fetch failed later? ns replaced
      std::lock_guard<std::mutex> lk(g_dataMu);
      // drop result if the account slot was removed or replaced while fetching
      if (i < g_accSt.size() && i < g_cfg.accounts.size() && g_cfg.accounts[i].key == a.key && g_cfg.accounts[i].provider == a.provider) g_accSt[i] = fresh;
    } else {
      std::lock_guard<std::mutex> lk(g_dataMu);
      if (i < g_accSt.size() && i < g_cfg.accounts.size() && g_cfg.accounts[i].key == a.key && g_cfg.accounts[i].provider == a.provider) {
        g_accSt[i].ok = false; g_accSt[i].stale = true;
        copyC(g_accSt[i].err, sizeof(g_accSt[i].err), err.c_str());
      }
    }
  }
}

// ---------------------------------------------------------------- Stocks
static void stockFillBasicsPub(StockQuote& q, const std::string& sym) {
  memset(&q, 0, sizeof(q));
  copyC(q.sym, sizeof(q.sym), sym.c_str());
  if (sym.size() > 2) copyC(q.code, sizeof(q.code), sym.c_str() + 2);
  if (sym.rfind("sh", 0) == 0) { copyC(q.mkt, sizeof(q.mkt), "SH"); copyC(q.cur, sizeof(q.cur), "¥"); q.dec = 2; }
  else if (sym.rfind("sz", 0) == 0) { copyC(q.mkt, sizeof(q.mkt), "SZ"); copyC(q.cur, sizeof(q.cur), "¥"); q.dec = 2; }
  else if (sym.rfind("hk", 0) == 0) { copyC(q.mkt, sizeof(q.mkt), "HK"); copyC(q.cur, sizeof(q.cur), "HK$"); q.dec = 3; }
  else if (sym.rfind("us", 0) == 0) { copyC(q.mkt, sizeof(q.mkt), "US"); copyC(q.cur, sizeof(q.cur), "$"); q.dec = 3; }
  else { copyC(q.mkt, sizeof(q.mkt), "??"); q.dec = 2; }
}
void stockFillBasics(StockQuote& q, const std::string& sym) { stockFillBasicsPub(q, sym); }

static void gbkToUtf8(const char* src, size_t len, char* dst, size_t dn) {
  size_t o = 0, i = 0;
  if (!dst || dn == 0) return;
  while (i < len && o + 4 < dn) {
    uint8_t b = (uint8_t)src[i];
    if (b < 0x80) { dst[o++] = (char)b; i++; }
    else if (b >= 0xB0 && b <= 0xF7 && i + 1 < len) {
      uint8_t b2 = (uint8_t)src[i + 1];
      if (b2 >= 0xA1 && b2 <= 0xFE) {
        uint16_t u = GBK_TABLE[(b - 0xB0) * 94 + (b2 - 0xA1)];
        if (u == 0) dst[o++] = '?';
        else if (u < 0x800) { dst[o++] = (char)(0xC0 | (u >> 6)); dst[o++] = (char)(0x80 | (u & 0x3F)); }
        else { dst[o++] = (char)(0xE0 | (u >> 12)); dst[o++] = (char)(0x80 | ((u >> 6) & 0x3F)); dst[o++] = (char)(0x80 | (u & 0x3F)); }
      } else dst[o++] = '?';
      i += 2;
    } else { dst[o++] = '?'; i += (i + 1 < len) ? 2 : 1; }
  }
  dst[o] = 0;
}

static void fmtVol(char* out, size_t n, double v, bool lot) {
  const char* unit = lot ? "手" : "股";
  if (v >= 1e8) snprintf(out, n, "%.2f亿%s", v / 1e8, unit);
  else if (v >= 1e4) snprintf(out, n, "%.2f万%s", v / 1e4, unit);
  else if (v >= 1.0) snprintf(out, n, "%.0f%s", v, unit);
  else snprintf(out, n, "—");
}
static double sval(cJSON* v) {
  if (!v || !cJSON_IsString(v) || !v->valuestring) return 0;
  return atof(v->valuestring);
}
static bool parseTencentQuote(const std::string& sym, const std::string& payload, StockQuote& q) {
  std::string f[40]; int n = 0; size_t start = 0;
  for (size_t i = 0; i <= payload.size() && n < 40; i++) {
    if (i == payload.size() || payload[i] == '~') { f[n++] = payload.substr(start, i - start); start = i + 1; }
  }
  if (n < 35 || f[3].empty()) return false;
  double price = atof(f[3].c_str()); if (price <= 0) return false;
  stockFillBasicsPub(q, sym);
  gbkToUtf8(f[1].c_str(), f[1].size(), q.name, sizeof(q.name));
  if (!q.name[0]) copyC(q.name, sizeof(q.name), q.code);
  size_t dot = f[3].find('.');
  int d = dot == std::string::npos ? 0 : (int)(f[3].size() - dot - 1);
  if (d <= 4) q.dec = (uint8_t)d;
  q.price = (float)price; q.prev = (float)atof(f[4].c_str()); q.open = (float)atof(f[5].c_str());
  q.chg = (float)atof(f[31].c_str()); q.pct = (float)atof(f[32].c_str());
  q.high = (float)atof(f[33].c_str()); q.low = (float)atof(f[34].c_str());
  q.turnover = (float)atof(f[38].c_str());
  bool lot = sym.rfind("sh", 0) == 0 || sym.rfind("sz", 0) == 0;
  double vol = atof(f[36].c_str()); if (vol <= 0) vol = atof(f[6].c_str());
  fmtVol(q.vol, sizeof(q.vol), vol, lot);
  double amt = atof(f[37].c_str());
  q.amountYi = lot ? amt / 10000.0 : amt / 1e8;
  q.ok = true; q.stale = false; q.fetchedAt = nowSec();
  return true;
}

void stocksFetchAll() {
  std::vector<std::string> syms;
  { std::lock_guard<std::mutex> lk(g_dataMu); syms = g_cfg.stocks; }
  if (syms.empty()) return;
  std::string url = "https://qt.gtimg.cn/q=";
  for (size_t i = 0; i < syms.size(); i++) { if (i) url += ","; url += syms[i]; }
  long code = 0, lat = 0; std::string body, err;
  bool ok = httpGet(url, "", body, code, lat, err);
  if (!ok) {
    std::lock_guard<std::mutex> lk(g_dataMu);
    for (auto& q : g_stk) if (q.ok) q.stale = true;
    return;
  }
  int okc = 0; size_t pos = 0;
  while (pos < body.size()) {
    size_t eol = body.find('\n', pos); if (eol == std::string::npos) eol = body.size();
    std::string line = body.substr(pos, eol - pos); pos = eol + 1;
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    if (line.rfind("v_", 0) != 0) continue;
    size_t eq = line.find('='); if (eq == std::string::npos) continue;
    std::string key = line.substr(2, eq - 2);
    size_t q1 = line.find('"', eq), q2 = line.rfind('"');
    if (q1 == std::string::npos || q2 == std::string::npos || q2 <= q1) continue;
    std::string payload = line.substr(q1 + 1, q2 - q1 - 1);
    std::lock_guard<std::mutex> lk(g_dataMu);
    for (size_t i = 0; i < g_stk.size(); i++) {
      if (strcasecmp(g_stk[i].sym, key.c_str()) == 0) {
        StockQuote old = g_stk[i];
        StockQuote q = old;
        if (i < syms.size() && parseTencentQuote(syms[i], payload, q)) { q.npts = old.npts; memcpy(q.pts, old.pts, sizeof(q.pts)); g_stk[i] = q; okc++; }
        break;
      }
    }
  }
  if (okc > 0) { for (int i = 0; i < (int)g_stk.size(); i++) stockFetchMinute(i); }
}

bool stockFetchMinute(int idx) {
  if (idx < 0 || idx >= (int)g_stk.size()) return false;
  std::string sym; bool okq;
  { std::lock_guard<std::mutex> lk(g_dataMu); sym = g_stk[idx].sym; okq = g_stk[idx].ok; }
  if (!okq) return false;
  std::string url = (sym.rfind("us", 0) == 0) ? "https://web.ifzq.gtimg.cn/appstock/app/usMinute/query?code=" + sym
                                               : "https://web.ifzq.gtimg.cn/appstock/app/minute/query?code=" + sym;
  long code = 0, lat = 0; std::string body, err;
  if (!httpGet(url, "", body, code, lat, err)) return false;
  cJSON* doc = cJSON_Parse(body.c_str()); if (!doc) return false;
  cJSON* arr = getObj(getObj(getObj(getObj(doc, "data"), sym.c_str()), "data"), "data");
  if (!arr || !cJSON_IsArray(arr)) { cJSON_Delete(doc); return false; }
  int n = cJSON_GetArraySize(arr);
  if (n < 2) { cJSON_Delete(doc); return false; }
  int step = (n + STOCK_PTS - 1) / STOCK_PTS; if (step < 1) step = 1;
  float pts[STOCK_PTS]; int cnt = 0;
  for (int i = 0; i < n && cnt < STOCK_PTS; i += step) {
    cJSON* it = cJSON_GetArrayItem(arr, i);
    if (!it || !cJSON_IsString(it)) continue;
    const char* sp = strchr(it->valuestring, ' '); if (!sp) continue;
    float p = (float)atof(sp + 1); if (p > 0) pts[cnt++] = p;
  }
  if (cnt > 0) {
    cJSON* last = cJSON_GetArrayItem(arr, n - 1);
    if (last && cJSON_IsString(last)) {
      const char* sp = strchr(last->valuestring, ' '); float p = sp ? (float)atof(sp + 1) : 0;
      if (p > 0 && pts[cnt - 1] != p) { if (cnt < STOCK_PTS) pts[cnt++] = p; else pts[STOCK_PTS - 1] = p; }
    }
  }
  cJSON_Delete(doc);
  if (cnt < 2) return false;
  std::lock_guard<std::mutex> lk(g_dataMu);
  memcpy(g_stk[idx].pts, pts, cnt * sizeof(float));
  g_stk[idx].npts = (uint8_t)cnt;
  return true;
}