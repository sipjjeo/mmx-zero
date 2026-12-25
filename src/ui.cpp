#include "ui.h"
#include "gfx.h"
#include "imu.h"
#include "eco.h"
#include "camera.h"
#include "portal.h"
#include "font/ui_fonts.h"
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <algorithm>

enum Screen { SCR_HOME = 0, SCR_ACCOUNTS, SCR_ACCOUNT, SCR_STOCKS, SCR_STOCK, SCR_IMU, SCR_ECO, SCR_SYS, SCR_PORTAL, SCR_THEME_OVERLAY };
enum ImuSub { SUB_LIVE = 0, SUB_COMPASS, SUB_HUD, SUB_ATT, SUB_CAL, SUB_GEST, SUB_COUNT };

static int s_screen = SCR_HOME;
static int s_accSel = 0, s_stkSel = 0, s_accScroll = 0, s_stkScroll = 0;
static int s_imuSub = SUB_LIVE;
static int s_gestSel = 0;
static int s_themeSel = 0;
static bool s_exit = false;
static std::string s_toast;
static double s_toastUntil = 0;
static double s_now = 0;
static float s_rollBias = 0, s_pitchBias = 0;
static bool s_magAnomDemo = false;
static bool s_gestureOn[5] = {true, false, false, false, false};

struct Snapshot {
  std::vector<AccState> acc;
  std::vector<StockQuote> stk;
  std::vector<AccountCfg> cfgAcc;
  std::vector<std::string> cfgStk;
};
static Snapshot s_snap;

void uiInit() { uiToast("MMX-Zero 已启动 · TAB 切换页面", 2200); }
void uiSetState(int screen, int imuSub, int sel) { s_screen = screen; s_imuSub = imuSub; if (screen == SCR_ACCOUNTS || screen == SCR_ACCOUNT) s_accSel = sel; if (screen == SCR_STOCKS || screen == SCR_STOCK) s_stkSel = sel; if (screen == SCR_IMU && imuSub == SUB_GEST) s_gestSel = sel; }
void uiSetEcoDemo(int on) { s_magAnomDemo = on != 0; }
void uiSetSimMagAnomaly(bool on) { s_magAnomDemo = on; }
void uiToast(const std::string& msg, int ms) { s_toast = msg; s_toastUntil = s_now + ms / 1000.0; }
void uiGotoScreen(int s) { if (s >= 0 && s <= SCR_THEME_OVERLAY) s_screen = s; }
void uiGetState(int* screen, int* imuSub) { if (screen) *screen = s_screen; if (imuSub) *imuSub = s_imuSub; }
bool uiWantsExit() { return s_exit; }
bool uiIsHud() { return s_screen == SCR_IMU && s_imuSub == SUB_HUD; }
// Entering the HUD page turns the AR camera on once per visit: the page is useless without a
// live view, and CardputerZero already has the IMX219 wired, so no extra action is required.
// Leaving the page clears the latch, so a manual "C" off stays off until the page is re-entered.
static bool s_hudCamLatched = false;
void uiMaintain() {
  if (!uiIsHud()) { s_hudCamLatched = false; return; }
  if (s_hudCamLatched) return;
  s_hudCamLatched = true;
  if (camAvailable() && !camEnabled()) camToggle();
}
static void cycleTheme(int next, const char* why);
// Hardware shake (already validated by imu.cpp): only changes theme on the home screen,
// never while browsing sub-pages / HUD / calibration.
bool uiOnShake() {
  if (!g_cfg.imu || !g_cfg.shakeEnabled) return false;
  if (s_screen != SCR_HOME) return false;
  int nt = g_cfg.theme % 6 + 1;
  cycleTheme(nt, "摇一摇 →");
  return true;
}

static int tabOf(int scr) {
  if (scr == SCR_HOME) return 0;
  if (scr == SCR_ACCOUNTS || scr == SCR_ACCOUNT) return 1;
  if (scr == SCR_STOCKS || scr == SCR_STOCK) return 2;
  if (scr == SCR_IMU) return 3;
  if (scr == SCR_ECO) return 4;
  return 5;
}
static void gotoTab(int t) {
  switch (t) {
    case 0: s_screen = SCR_HOME; break;
    case 1: s_screen = SCR_ACCOUNTS; break;
    case 2: s_screen = SCR_STOCKS; break;
    case 3: s_screen = SCR_IMU; break;
    case 4: s_screen = SCR_ECO; break;
    default: s_screen = SCR_SYS; break;
  }
}
static void cycleTheme(int next, const char* why) {
  g_cfg.theme = next;
  g_themeIdx = (next - 1) % 6;
  saveConfig();
  char b[64]; snprintf(b, sizeof(b), "%s 主题 %d/%d %s", why, next, 6, TH[g_themeIdx].name);
  uiToast(b, 1600);
}
static const char* provName(const std::string& p) {
  if (p == "minimax") return "MiniMax";
  if (p == "deepseek") return "DeepSeek";
  if (p == "kimi") return "Kimi";
  if (p == "siliconflow") return "硅基流动";
  if (p == "openrouter") return "OpenRouter";
  if (p == "doubao") return "豆包方舟";
  return p.c_str();
}
static uint16_t provColor(const std::string& p) {
  if (p == "minimax") return C_ACC;
  if (p == "deepseek") return C_BLUE;
  if (p == "kimi") return C_WARN;
  if (p == "siliconflow") return (uint16_t)RGB565(160, 130, 255);
  if (p == "openrouter") return C_TX;
  return C_DIM;
}
static std::string fmtMoney(double v, const char* cur) {
  char b[48]; snprintf(b, sizeof(b), "%s%.2f", cur ? cur : "", v); return b;
}

// ---------------------------------------------------------------- chrome
static void drawPill(int x, int y, const std::string& t, uint16_t bg, uint16_t fg, int h = 12) {
  int w = textW(mmxF10, t) + 10;
  roundRectFill(x, y, w, h, h / 2, bg);
  drawText(x + w / 2, y + h / 2, mmxF10, fg, t, 1, 1);
}
static void drawTopbar(const std::string& title) {
  int h = 16;
  fill(0, 0, SCR_W, h, C_STAT);
  hline(0, h - 1, SCR_W, C_LINE);
  fillCircle(7, 8, 3, C_ACC);
  drawText(13, 8, mmxF10, C_ACC, "MMX·ZERO");
  int tx = 72;
  drawText(tx, 8, mmxF12, C_TX, title);
  // right cluster
  int rx = 316;
  if (g_ecoProbe.hasBat) {
    char b[16]; snprintf(b, sizeof(b), "%d%%", g_ecoProbe.batPct);
    rx -= textW(mmxF10, b);
    drawText(rx, 8, mmxF10, g_ecoProbe.batPct <= 20 ? C_RED : C_DIM, b);
    rx -= 5;
  }
  const char* ecoTxt = "OFF";
  if (g_ecoEnabled) {
    switch (g_ecoState) { case ECO_ACTIVE: ecoTxt = "ACT"; break; case ECO_ECO: ecoTxt = "ECO"; break; case ECO_DOZE: ecoTxt = "DOZ"; break; case ECO_HIB: ecoTxt = "HIB"; break; default: ecoTxt = "SUS"; break; }
  }
  // WiFi state from CardputerZero's own STA link (no AP portal needed)
  const char* wt = "WiFi";
  int ww = textW(mmxF10, wt);
  rx -= ww;
  drawText(rx, 8, mmxF10, wifiUp() ? C_ACC : C_DOT, wt);
  rx -= 6;
  int ew = textW(mmxF10, ecoTxt) + 10;
  rx -= ew;
  roundRectFill(rx, 2, ew, 12, 6, g_ecoState == ECO_ACTIVE ? C_AREA : C_CARD);
  drawText(rx + ew / 2, 8, mmxF10, g_ecoState == ECO_ACTIVE ? C_ACC : C_WARN, ecoTxt, 1, 1);
  rx -= 5;
  time_t now = time(NULL); struct tm tmv; localtime_r(&now, &tmv);
  char tb[8]; strftime(tb, sizeof(tb), "%H:%M", &tmv);
  rx -= textW(mmxF10, tb);
  drawText(rx, 8, mmxF10, C_TX, tb);
}
static void drawFooter(const std::string& left, const std::string& right) {
  int y = SCR_H - 18;
  fill(0, y, SCR_W, 18, C_STAT);
  hline(0, y, SCR_W, C_LINE);
  drawText(4, y + 9, mmxF10, C_DIM, truncText(mmxF10, left, 170));
  drawText(316, y + 9, mmxF10, C_DIM2, truncText(mmxF10, right, 150), 2);
}
static void drawToast() {
  if (s_toast.empty() || s_now > s_toastUntil) return;
  int w = std::min(300, textW(mmxF10, s_toast) + 18);
  int x = (SCR_W - w) / 2, y = 130;
  roundRectFill(x, y, w, 18, 5, C_STAT);
  roundRect(x, y, w, 18, 5, C_ACC);
  drawText(SCR_W / 2, y + 9, mmxF10, C_TX, truncText(mmxF10, s_toast, w - 12), 1, 1);
}

static void drawBar(int x, int y, int w, int h, float frac, uint16_t c, uint16_t bgc) {
  frac = std::max(0.0f, std::min(1.0f, frac));
  roundRectFill(x, y, w, h, h / 2, bgc);
  int fw = (int)lroundf(frac * w);
  if (fw > 0) roundRectFill(x, y, std::max(h, fw), h, h / 2, c);
}
static uint16_t usageColor(float pct) { return pct >= 90 ? C_RED : (pct >= 70 ? C_WARN : C_ACC); }

static void drawRing(int cx, int cy, int r, int thick, float frac, uint16_t c, uint16_t bgc) {
  arc(cx, cy, r, 0, 360, bgc, thick);
  frac = std::max(0.0f, std::min(1.0f, frac));
  if (frac > 0.005f) arc(cx, cy, r, -90, -90 + 360 * frac, c, thick);
}

static void drawSpark(int x, int y, int w, int h, const float* pts, int n, float prev, uint16_t c, uint16_t refC, bool dashedRef) {
  if (n < 2) { hline(x, y + h / 2, w, C_LINE); return; }
  float mn = pts[0], mx = pts[0];
  for (int i = 1; i < n; i++) { mn = std::min(mn, pts[i]); mx = std::max(mx, pts[i]); }
  if (prev > 0) { mn = std::min(mn, prev); mx = std::max(mx, prev); }
  if (mx - mn < 1e-6f) { mx += 0.5f; mn -= 0.5f; }
  float pad = (mx - mn) * 0.08f; mn -= pad; mx += pad;
  auto Y = [&](float v) { return y + h - 1 - (int)lroundf((v - mn) / (mx - mn) * (h - 1)); };
  if (prev > 0) {
    int py = Y(prev);
    if (dashedRef) { for (int i = x; i < x + w; i += 4) hline(i, py, std::min(2, x + w - i), refC); }
    else hline(x, py, w, refC);
  }
  int lx = x, ly = Y(pts[0]);
  for (int i = 1; i < n; i++) {
    int cx = x + (int)lroundf((float)i / (n - 1) * (w - 1)), cy = Y(pts[i]);
    line(lx, ly, cx, cy, c);
    lx = cx; ly = cy;
  }
}

// 首页窗口卡：环下方只放极短的重置倒计时，避免两条长文案互相压字
static std::string fmtDurShort(long long sec) {
  if (sec <= 0 || sec > 365LL * 86400) return "--";
  char b[24];
  if (sec >= 86400) snprintf(b, sizeof(b), "%lld天", sec / 86400);
  else if (sec >= 3600) snprintf(b, sizeof(b), "%lld时", sec / 3600);
  else snprintf(b, sizeof(b), "%lld分", sec / 60);
  return b;
}

// ---------------------------------------------------------------- Home
static void drawHome() {
  int n = (int)s_snap.acc.size();
  // hero card
  int x = 4, y = 18, w = 194, h = 118;
  roundRectFill(x, y, w, h, 5, C_CARD);
  roundRect(x, y, w, h, 5, C_LINE);
  if (n == 0) {
    drawText(x + w / 2, y + 34, mmxF12, C_TX, "尚未添加账号", 1, 1);
    drawText(x + w / 2, y + 56, mmxF10, C_DIM, "按 W 打开 Web 门户", 1, 1);
    drawText(x + w / 2, y + 72, mmxF10, C_DIM, "输入屏幕上 PIN 添加 API Key", 1, 1);
    drawText(x + w / 2, y + 92, mmxF10, C_DIM2, "支持 MiniMax · DeepSeek · Kimi", 1, 1);
  } else {
    auto& a = s_snap.cfgAcc[0]; auto& st = s_snap.acc[0];
    uint16_t pc = provColor(a.provider);
    fillCircle(x + 12, y + 14, 3, pc);
    drawText(x + 19, y + 14, mmxF12, pc, provName(a.provider));
    std::string lb = a.label.empty() ? "" : a.label;
    if (!lb.empty()) drawText(x + w - 8, y + 14, mmxF10, C_DIM, truncText(mmxF10, lb, 70), 2, 1);
    if (!st.ok) {
      drawText(x + w / 2, y + 48, mmxF12, C_RED, "获取失败", 1, 1);
      drawText(x + w / 2, y + 68, mmxF10, C_DIM, truncText(mmxF10, st.err[0] ? st.err : "网络不可用 / Key 无效", w - 20), 1, 1);
      drawText(x + w / 2, y + 86, mmxF10, C_DIM2, "网络恢复后按 R 重试", 1, 1);
    } else if (st.kind == ACC_WINDOW) {
      float f5 = st.w5.limitPct > 0.1 ? (float)(st.w5.usedPct / st.w5.limitPct) : 0;
      float fw = st.wk.limitPct > 0.1 ? (float)(st.wk.usedPct / st.wk.limitPct) : 0;
      int cy = y + 50, r = 22;
      int c1 = x + 50, c2 = x + 118;
      drawRing(c1, cy, r, 5, st.w5.unknown ? 0 : f5, usageColor(f5 * 100), C_LINE);
      drawRing(c2, cy, r, 5, st.wk.unknown ? 0 : fw, usageColor(fw * 100), C_BLUE);
      char b[24];
      if (st.w5.unknown) drawText(c1, cy, mmxF12, C_DIM, "—", 1, 1); else { snprintf(b, sizeof(b), "%d%%", (int)lroundf(f5 * 100)); drawText(c1, cy, mmxF12, C_TX, b, 1, 1); }
      if (st.wk.unknown) drawText(c2, cy, mmxF12, C_DIM, "—", 1, 1); else { snprintf(b, sizeof(b), "%d%%", (int)lroundf(fw * 100)); drawText(c2, cy, mmxF12, C_TX, b, 1, 1); }
      drawText(c1, cy + r + 8, mmxF10, C_DIM, "5H 已用");
      drawText(c1, cy + r + 21, mmxF10, st.w5.status == 3 ? C_RED : C_DIM2, st.w5.status == 3 ? "已用尽" : ("剩 " + fmtDurShort(st.w5.resetAt - nowSec())), 1, 1);
      drawText(c2, cy + r + 8, mmxF10, C_DIM, "周 已用");
      drawText(c2, cy + r + 21, mmxF10, st.wk.status == 3 ? C_RED : C_DIM2, st.wk.status == 3 ? "已用尽" : ("剩 " + fmtDurShort(st.wk.resetAt - nowSec())), 1, 1);
      // pace
      std::string pace = "节奏 正常";
      if (!st.w5.unknown) {
        float remain = 1 - f5;
        float timeRemain = st.w5.windowMs > 0 ? std::max(0.0f, std::min(1.0f, (float)((double)(st.w5.resetAt - nowSec()) / ((double)st.w5.windowMs / 1000.0)))) : 1.0f;
        if (remain < timeRemain - 0.12f) pace = "节奏 偏快";
        else if (remain > timeRemain + 0.18f) pace = "节奏 从容";
      }
      drawText(x + 12, y + h - 13, mmxF10, C_DIM2, truncText(mmxF10, pace + " · " + (st.stale ? "缓存" : "实时"), 104));
      char lag[24]; snprintf(lag, sizeof(lag), "%ums", (unsigned)st.latencyMs);
      drawText(x + w - 8, y + h - 13, mmxF10, C_DIM2, lag, 2, 1);
    } else if (st.kind == ACC_BALANCE) {
      std::string sym = strcmp(st.currency, "USD") == 0 ? "$" : "¥";
      std::string amt = sym + fmtMoney(st.balance, "");
      drawText(x + 12, y + 34, mmxF10, C_DIM, std::string("余额 ") + st.currency);
      drawText(x + 12, y + 60, mmxF12, st.available ? C_TX : C_RED, amt, 0, 1, 2);
      std::string sub = "可用";
      if (!st.available) sub = "余额不足";
      drawText(x + 12, y + 84, mmxF10, st.available ? C_ACC : C_RED, sub);
      if (st.granted >= 0 || st.toppedUp >= 0) {
        char b[64]; snprintf(b, sizeof(b), "赠送 %.2f · 充值 %.2f", st.granted >= 0 ? st.granted : 0.0, st.toppedUp >= 0 ? st.toppedUp : 0.0);
        drawText(x + 12, y + 98, mmxF10, C_DIM, b);
      }
      if (st.ntrend >= 2) {
        int w2 = 60; drawSpark(x + w - w2 - 10, y + 28, w2, 24, st.trend, st.ntrend, -1, C_ACC, C_LINE, false);
      }
      drawText(x + w - 8, y + h - 13, mmxF10, C_DIM2, "余额 · " + std::string(st.source), 2, 1);
    } else if (st.kind == ACC_UNSUPPORTED) {
      drawText(x + 12, y + 44, mmxF12, C_DIM, "仅保存 Key");
      drawText(x + 12, y + 64, mmxF10, C_DIM, "该厂商无公开额度查询接口");
      drawText(x + 12, y + 80, mmxF10, C_DIM2, truncText(mmxF10, st.note, w - 24));
    }
  }
  // right column: other accounts
  int rx = 202, rw = 114, ry = 18;
  if (n > 1) {
    int show = std::min(n - 1, 4);
    for (int i = 0; i < show; i++) {
      auto& a = s_snap.cfgAcc[i + 1]; auto& st = s_snap.acc[i + 1];
      int yy = ry + i * 30;
      roundRectFill(rx, yy, rw, 28, 4, C_CARD);
      fillCircle(rx + 8, yy + 10, 3, provColor(a.provider));
      drawText(rx + 15, yy + 10, mmxF10, C_TX, truncText(mmxF10, provName(a.provider), 62));
      drawText(rx + rw - 6, yy + 10, mmxF10, st.ok ? C_TX : C_RED, st.ok ? (st.kind == ACC_WINDOW ? std::to_string((int)lroundf(st.w5.usedPct)) + "%" : fmtMoney(st.balance, st.currency)) : "ERR", 2, 1);
      float fr = 0; uint16_t cc = C_LINE;
      if (st.ok && st.kind == ACC_WINDOW) { fr = (float)(st.w5.usedPct / 100.0); cc = usageColor((float)st.w5.usedPct); }
      else if (st.ok && st.kind == ACC_BALANCE) { fr = (float)std::min(1.0, st.balance / 100.0); cc = C_ACC; }
      drawBar(rx + 8, yy + 20, rw - 16, 3, fr, cc, C_LINE);
    }
    if (n - 1 > 4) drawText(rx + rw, ry + 4 * 30 - 3, mmxF10, C_DIM2, "+" + std::to_string(n - 5) + " 更多", 2, 1);
  } else {
    roundRectFill(rx, ry, rw, 118, 4, C_CARD);
    drawText(rx + 8, ry + 12, mmxF10, C_ACC, "快捷入口");
    const char* tips[5] = {"TAB 切换 6 大模块", "I  传感器 9 轴", "O  ECO-Zero 节能", "W  Web 门户", "R  立即刷新"};
    for (int i = 0; i < 5; i++) drawText(rx + 8, ry + 30 + i * 17, mmxF10, C_DIM, tips[i]);
  }
  // ticker
  int ty = 140;
  roundRectFill(4, ty, SCR_W - 8, 10, 3, C_BG);
  if (!s_snap.stk.empty() && s_snap.stk[0].ok) {
    auto& q = s_snap.stk[0];
    char b[96]; snprintf(b, sizeof(b), "▸ %s %s %.2f %+.2f%%", q.mkt, q.name, q.price, q.pct);
    uint16_t c = q.pct >= 0 ? C_UP : C_DOWN;
    drawText(8, ty + 6, mmxF10, c, truncText(mmxF10, b, SCR_W - 16));
  } else {
    drawText(8, ty + 6, mmxF10, C_DIM2, "自选行情 · 等待刷新（R）");
  }
  drawFooter("1/6 首页 · TAB 切换模块", "ENTER 进入 · R 刷新");
}

// ---------------------------------------------------------------- Accounts
static void drawAccounts() {
  int n = (int)s_snap.acc.size();
  drawTopbar("AI 额度");
  if (n == 0) {
    drawText(SCR_W / 2, 70, mmxF12, C_TX, "还没有账号", 1, 1);
    drawText(SCR_W / 2, 92, mmxF10, C_DIM, "按 W 打开 Web 门户 · 输入屏幕 PIN", 1, 1);
    drawText(SCR_W / 2, 108, mmxF10, C_DIM, "支持 MiniMax / DeepSeek / Kimi / 硅基流动 / OpenRouter / 豆包", 1, 1);
    drawFooter("0 个账号", "TAB 切换 · W 门户");
    return;
  }
  const int rowH = 26, vis = 5;
  if (s_accSel < 0) s_accSel = 0; if (s_accSel >= n) s_accSel = n - 1;
  if (s_accSel < s_accScroll) s_accScroll = s_accSel;
  if (s_accSel >= s_accScroll + vis) s_accScroll = s_accSel - vis + 1;
  for (int r = 0; r < vis && s_accScroll + r < n; r++) {
    int i = s_accScroll + r, y = 18 + r * rowH;
    auto& a = s_snap.cfgAcc[i]; auto& st = s_snap.acc[i];
    bool sel = (i == s_accSel);
    roundRectFill(4, y, SCR_W - 8, rowH - 2, 4, sel ? C_AREA : C_CARD);
    if (sel) { roundRect(4, y, SCR_W - 8, rowH - 2, 4, C_ACC); fill(4, y + 4, 2, rowH - 10, C_ACC); }
    uint16_t pc = provColor(a.provider);
    fillCircle(14, y + 12, 3, pc);
    drawText(22, y + 11, mmxF12, pc, provName(a.provider));
    std::string sub = a.label.empty() ? maskKey(a.key) : a.label;
    int wprov = textW(mmxF12, provName(a.provider));
    drawText(22 + wprov + 6, y + 12, mmxF10, C_DIM2, truncText(mmxF10, sub, 62));
    std::string val; uint16_t vc = C_TX; float fr = 0; bool showBar = false;
    if (!st.ok) { val = "失败"; vc = C_RED; }
    else if (st.kind == ACC_WINDOW) {
      char b[32]; snprintf(b, sizeof(b), "%d%% / %d%%", (int)lroundf(st.w5.usedPct), (int)lroundf(st.wk.usedPct)); val = b;
      fr = (float)(st.w5.usedPct / 100.0); vc = usageColor((float)st.w5.usedPct); showBar = true;
    } else if (st.kind == ACC_BALANCE) { val = fmtMoney(st.balance, st.currency); vc = st.available ? C_ACC : C_RED; }
    else { val = "仅Key"; vc = C_DIM; }
    drawText(SCR_W - 10, y + 11, mmxF12, vc, val, 2, 1);
    if (showBar) drawBar(SCR_W - 92, y + 20, 80, 3, fr, vc, C_LINE);
    else if (st.stale && st.ok) drawText(SCR_W - 10, y + 20, mmxF10, C_DIM2, "缓存", 2, 1);
  }
  if (n > vis) drawText(SCR_W / 2, 18 + vis * rowH + 3, mmxF10, C_DIM2, (s_accScroll > 0 ? "▲ " : "") + std::to_string(s_accSel + 1) + "/" + std::to_string(n) + (s_accScroll + vis < n ? " ▼" : ""), 1, 1);
  drawFooter(std::to_string(n) + " 个账号 · 刷新 " + std::to_string(g_cfg.pollSec) + "s", "▲▼ 选择 · ENTER 详情 · W 门户");
}

static void drawAccountDetail() {
  int n = (int)s_snap.acc.size();
  if (n == 0) { s_screen = SCR_ACCOUNTS; return; }
  if (s_accSel >= n) s_accSel = n - 1;
  auto& a = s_snap.cfgAcc[s_accSel]; auto& st = s_snap.acc[s_accSel];
  drawTopbar("账号详情");
  uint16_t pc = provColor(a.provider);
  fillCircle(12, 27, 3, pc);
  drawText(19, 27, mmxF12, pc, provName(a.provider) + (a.label.empty() ? "" : " · " + a.label));
  drawText(316, 27, mmxF10, C_DIM2, maskKey(a.key), 2, 1);
  if (!st.ok) {
    roundRectFill(4, 40, SCR_W - 8, 40, 4, C_CARD);
    drawText(12, 52, mmxF12, C_RED, "获取失败");
    drawText(12, 68, mmxF10, C_DIM, truncText(mmxF10, st.err[0] ? st.err : "未知错误", 290));
  } else if (st.kind == ACC_WINDOW) {
    WindowState ws[2] = {st.w5, st.wk};
    const char* names[2] = {"5H 窗口", "周窗口"};
    for (int k = 0; k < 2; k++) {
      int y = 40 + k * 50;
      auto& w = ws[k];
      roundRectFill(4, y, SCR_W - 8, 46, 4, C_CARD);
      drawText(12, y + 12, mmxF12, C_TX, names[k]);
      float f = w.limitPct > 0.1 ? (float)(w.usedPct / w.limitPct) : 0;
      char b[64];
      snprintf(b, sizeof(b), "已用 %d%%", (int)lroundf(w.usedPct)); drawText(SCR_W - 10, y + 12, mmxF12, usageColor(w.usedPct), b, 2, 1);
      drawBar(12, y + 24, SCR_W - 24, 5, f, usageColor(w.usedPct), C_LINE);
      std::string s1 = w.status == 3 ? "状态 已用尽" : "状态 正常";
      std::string s2 = w.resetAt > 0 ? "重置 " + fmtDur(w.resetAt - nowSec()) : "重置时间未知";
      drawText(12, y + 37, mmxF10, C_DIM, s1 + " · " + s2);
    }
    drawText(4, 143, mmxF10, C_DIM2, std::string("来源 ") + st.source + " · 延迟 " + std::to_string(st.latencyMs) + "ms · " + (st.stale ? "缓存" : "实时"));
  } else if (st.kind == ACC_BALANCE) {
    roundRectFill(4, 40, SCR_W - 8, 98, 4, C_CARD);
    drawText(12, 52, mmxF10, C_DIM, std::string("可用余额 ") + st.currency);
    drawText(12, 74, mmxF12, st.available ? C_TX : C_RED, fmtMoney(st.balance, ""), 0, 1, 2);
    char b[96]; snprintf(b, sizeof(b), "赠送 %.2f · 充值 %.2f", st.granted >= 0 ? st.granted : 0.0, st.toppedUp >= 0 ? st.toppedUp : 0.0);
    drawText(12, 98, mmxF10, C_DIM, b);
    if (st.ntrend >= 2) { drawSpark(12, 108, SCR_W - 24, 22, st.trend, st.ntrend, -1, C_ACC, C_LINE, false); drawText(SCR_W - 10, 108, mmxF10, C_DIM2, "余额趋势"); }
    drawText(4, 143, mmxF10, C_DIM2, std::string("来源 ") + st.source + (st.note[0] ? "" : "") + " · 延迟 " + std::to_string(st.latencyMs) + "ms");
  } else {
    roundRectFill(4, 40, SCR_W - 8, 60, 4, C_CARD);
    drawText(12, 52, mmxF10, C_DIM, "该厂商已保存 Key，但无公开额度查询接口。");
    drawText(12, 68, mmxF10, C_DIM2, truncText(mmxF10, st.note, 290));
  }
  drawFooter(std::to_string(s_accSel + 1) + "/" + std::to_string(n) + " · 更新 " + fmtDur(nowSec() - st.fetchedAt) + "前", "◀▶ 换账号 · R 刷新 · ESC");
}

// ---------------------------------------------------------------- Stocks
static void drawStocks() {
  int n = (int)s_snap.stk.size();
  drawTopbar("自选股");
  if (n == 0) {
    drawText(SCR_W / 2, 70, mmxF12, C_TX, "自选列表为空", 1, 1);
    drawText(SCR_W / 2, 92, mmxF10, C_DIM, "按 W 打开门户添加 sh600519 / hk00700 / usAAPL", 1, 1);
    drawFooter("0 支", "TAB 切换");
    return;
  }
  const int rowH = 26, vis = 5;
  if (s_stkSel < 0) s_stkSel = 0; if (s_stkSel >= n) s_stkSel = n - 1;
  if (s_stkSel < s_stkScroll) s_stkScroll = s_stkSel;
  if (s_stkSel >= s_stkScroll + vis) s_stkScroll = s_stkSel - vis + 1;
  for (int r = 0; r < vis && s_stkScroll + r < n; r++) {
    int i = s_stkScroll + r, y = 18 + r * rowH;
    auto& q = s_snap.stk[i];
    bool sel = (i == s_stkSel);
    roundRectFill(4, y, SCR_W - 8, rowH - 2, 4, sel ? C_AREA : C_CARD);
    if (sel) roundRect(4, y, SCR_W - 8, rowH - 2, 4, C_ACC);
    uint16_t cc = q.ok ? (q.pct >= 0 ? C_UP : C_DOWN) : C_DIM;
    drawText(10, y + 8, mmxF12, C_TX, truncText(mmxF12, q.ok ? q.name : q.sym, 76));
    drawText(10, y + 19, mmxF10, C_DIM2, std::string(s_snap.cfgStk[i]) + (q.stale && q.ok ? " 缓存" : ""));
    if (q.npts >= 2) drawSpark(96, y + 4, 74, 18, q.pts, q.npts, q.prev, cc, C_LINE, true);
    if (q.ok) {
      drawText(250, y + 8, mmxF12, cc, fmtMoney(q.price, q.cur), 2, 1);
      char b[24]; snprintf(b, sizeof(b), "%+.2f%%", q.pct);
      drawText(306, y + 19, mmxF10, cc, b, 2, 1);
    } else {
      drawText(236, y + 9, mmxF12, C_DIM, "--", 2, 1);
    }
  }
  if (n > vis) drawText(SCR_W / 2, 18 + vis * rowH + 3, mmxF10, C_DIM2, std::to_string(s_stkSel + 1) + "/" + std::to_string(n), 1, 1);
  drawFooter(std::to_string(n) + " 支自选 · 腾讯行情", "▲▼ 选择 · ENTER 分时");
}

static void drawStockDetail() {
  int n = (int)s_snap.stk.size();
  if (n == 0) { s_screen = SCR_STOCKS; return; }
  if (s_stkSel >= n) s_stkSel = n - 1;
  auto& q = s_snap.stk[s_stkSel];
  drawTopbar("个股");
  if (!q.ok) {
    drawText(SCR_W / 2, 70, mmxF12, C_RED, "行情获取失败", 1, 1);
    drawText(SCR_W / 2, 90, mmxF10, C_DIM, std::string(s_snap.cfgStk[s_stkSel]) + " · 网络恢复后按 R", 1, 1);
    drawFooter("", "ESC 返回 · R 刷新");
    return;
  }
  uint16_t cc = q.pct >= 0 ? C_UP : C_DOWN;
  drawText(8, 26, mmxF12, C_TX, truncText(mmxF12, q.name, 120));
  drawText(8, 43, mmxF12, cc, fmtMoney(q.price, ""), 0, 1, 2);
  char b[48]; snprintf(b, sizeof(b), "%+.2f  %+.2f%%", q.chg, q.pct);
  drawText(8, 62, mmxF10, cc, b);
  // chart box
  int cx = 138, cy = 22, cw = 178, ch = 76;
  roundRectFill(cx, cy, cw, ch, 4, C_CARD);
  if (q.npts >= 2) drawSpark(cx + 4, cy + 4, cw - 8, ch - 8, q.pts, q.npts, q.prev, cc, C_LINE, true);
  else drawText(cx + cw / 2, cy + ch / 2, mmxF10, C_DIM2, "暂无分时数据", 1, 1);
  // stats grid
  char l[32], v[48];
  const char* lab[6] = {"今开", "最高", "最低", "昨收", "成交额", "换手率"};
  double val[6] = {q.open, q.high, q.low, q.prev, q.amountYi, q.turnover};
  for (int i = 0; i < 6; i++) {
    int col = i % 2, row = i / 2;
    int sx = 8 + col * 64, sy = 76 + row * 21;
    drawText(sx, sy, mmxF10, C_DIM2, lab[i]);
    if (i < 4) snprintf(v, sizeof(v), "%.2f", val[i]); else if (i == 4) snprintf(v, sizeof(v), "%.2f亿", val[i]); else snprintf(v, sizeof(v), "%.2f%%", val[i]);
    drawText(sx, sy + 11, mmxF10, C_TX, v);
  }
  drawText(138, 104, mmxF10, C_DIM, "成交量 " + std::string(q.vol));
  drawText(138, 118, mmxF10, C_DIM2, std::string("更新 ") + fmtDur(nowSec() - q.fetchedAt) + "前 · " + (q.stale ? "缓存" : "实时"));
  drawFooter(std::string(q.mkt) + " " + q.code + (q.npts >= 2 ? " · 分时 " + std::to_string(q.npts) + " 点" : ""), "◀▶ 换股 · R 刷新 · ESC");
}

// ---------------------------------------------------------------- IMU common
static void drawImuTabs(int cur) {
  // small sub-tab strip under topbar: 6 dots/labels
  const char* names[6] = {"实时", "指南针", "HUD", "姿态", "校准", "手势"};
  int x = 4, y = 19, h = 13;
  for (int i = 0; i < 6; i++) {
    int w = textW(mmxF10, names[i]) + 8;
    if (i == cur) roundRectFill(x, y, w, h, h / 2, C_ACC);
    drawText(x + w / 2, y + h / 2, mmxF10, i == cur ? C_BG : C_DIM, names[i], 1, 1);
    x += w + 2;
  }
}
static uint16_t barClampColor(float v, float lim) { float a = fabsf(v) / lim; return a > 0.8f ? C_RED : (a > 0.5f ? C_WARN : C_ACC); }

static void drawImuLive() {
  drawTopbar("传感器 · 实时");
  drawImuTabs(SUB_LIVE);
  int y = 34;
  const MmxFont& f = mmxF10;
  struct CardDef { const char* title; float v[3]; const char* unit; float lim; };
  float acc[3] = {g_imu.ax, g_imu.ay, g_imu.az};
  float gyr[3] = {g_imu.gx, g_imu.gy, g_imu.gz};
  float mg[3] = {g_imu.mx, g_imu.my, g_imu.mz};
  float lims[3] = {2.0f, 250.0f, 100.0f};
  float* vecs[3] = {acc, gyr, mg};
  const char* titles[3] = {"加速度 g", "角速度 °/s", "磁场 µT"};
  for (int k = 0; k < 3; k++) {
    int x = 4 + k * 106, w = 100, h = 80;
    roundRectFill(x, y, w, h, 4, C_CARD);
    drawText(x + 6, y + 8, f, C_ACC, titles[k]);
    for (int a = 0; a < 3; a++) {
      int ry = y + 22 + a * 17;
      const char* ax = (a == 0) ? "X" : (a == 1 ? "Y" : "Z");
      drawText(x + 6, ry, f, C_DIM2, ax);
      char b[24];
      if (k == 2 && !g_imu.hasMag && !g_imu.sim) snprintf(b, sizeof(b), "—"); else snprintf(b, sizeof(b), (k == 0 ? "%+.2f" : "%+.1f"), vecs[k][a]);
      drawText(x + w - 6, ry, f, C_TX, b, 2, 1);
      drawBar(x + 6, ry + 8, w - 12, 2, fabsf(vecs[k][a]) / lims[k], barClampColor(vecs[k][a], lims[k]), C_LINE);
    }
  }
  int y2 = 116;
  roundRectFill(4, y2, SCR_W - 8, 32, 4, C_CARD);
  char b[160];
  if (g_imu.hasImu || g_imu.sim) {
    snprintf(b, sizeof(b), "Roll %+.1f°  Pitch %+.1f°  Yaw %s  %+.1f°C", g_imu.roll, g_imu.pitch, isnan(g_imu.yaw) ? "—" : (std::to_string((int)lroundf(g_imu.yaw)) + "°").c_str(), g_imu.temp);
    drawText(10, y2 + 8, f, C_TX, b);
    if (g_imu.sim) snprintf(b, sizeof(b), "|a| %.3fg  |B| %.1fµT  SIM 演示", g_imu.gforce, g_imu.magField);
    else snprintf(b, sizeof(b), "|a| %.3fg |B| %.1fµT %s", g_imu.gforce, g_imu.magField, g_imu.hasMag ? "BMI270+BMM150" : "BMI270 6轴");
    drawText(10, y2 + 22, f, g_imu.sim ? C_WARN : C_DIM, b);
  } else {
    drawText(SCR_W / 2, y2 + 16, f, C_WARN, "未检测到 IMU（Lite 版本？）", 1, 1);
  }
  {
    char fb[96];
    if (g_imu.sim) snprintf(fb, sizeof(fb), "步 — · 轴 %s · 模拟数据", imuMountLabel(g_imu.mount));
    else snprintf(fb, sizeof(fb), "步 %s · 轴 %s · %.0f/%.0f/%.0fHz", g_imu.steps < 0 ? "—" : std::to_string(g_imu.steps).c_str(), imuMountLabel(g_imu.mount), g_imu.accRateHz, g_imu.gyrRateHz, g_imu.magRateHz);
    drawFooter(fb, "A 轴装 · ▲▼ 换页");
  }
}

static void drawCompass() {
  drawTopbar("传感器 · 指南针");
  drawImuTabs(SUB_COMPASS);
  int cx = 76, cy = 92, r = 58;
  fillCircle(cx, cy, r + 4, C_CARD);
  circle(cx, cy, r + 4, C_LINE);
  circle(cx, cy, r + 3, C_LINE);
  float hdg = g_imu.heading;
  bool haveHeading = !isnan(hdg) && (g_imu.sim || g_imu.hasMag);
  if (!haveHeading) hdg = 0;
  const char* card8[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  for (int d = 0; d < 360; d += 5) {
    float a = (float)(d - hdg - 90); // top = heading
    float rad = a * 3.14159f / 180.0f;
    bool major = (d % 30 == 0);
    bool mid = (d % 15 == 0);
    int r0 = r - (major ? 9 : (mid ? 6 : 3)), r1 = r - 1;
    uint16_t cc = major ? C_TX : C_DIM2;
    if (major && ((d % 360) == 0 || d == 90 || d == 180 || d == 270)) cc = (d == 0 ? C_RED : C_TX);
    int x0 = cx + (int)lroundf(r0 * cosf(rad)), y0 = cy + (int)lroundf(r0 * sinf(rad));
    int x1 = cx + (int)lroundf(r1 * cosf(rad)), y1 = cy + (int)lroundf(r1 * sinf(rad));
    line(x0, y0, x1, y1, cc);
    if (major) {
      float lr = (float)(r - 20);
      int lx = cx + (int)lroundf(lr * cosf(rad)), ly = cy + (int)lroundf(lr * sinf(rad));
      if (d % 90 == 0) drawText(lx, ly, mmxF12, (d == 0 ? (haveHeading ? C_RED : C_DIM) : C_TX), card8[d / 45], 1, 1);
      else drawText(lx, ly, mmxF10, C_DIM, std::to_string(d), 1, 1);
    }
  }
  // center readout
  if (haveHeading) {
    char b[16]; snprintf(b, sizeof(b), "%d°", ((int)lroundf(hdg)) % 360);
    drawText(cx, cy - 2, mmxF12, C_TX, b, 1, 1, 2);
    drawText(cx, cy + 16, mmxF10, C_ACC, card8[(((int)lroundf(hdg / 45.0f)) % 8 + 8) % 8], 1, 1);
  } else {
    drawText(cx, cy, mmxF12, C_WARN, "无磁力计", 1, 1);
    drawText(cx, cy + 16, mmxF10, C_DIM, "航向不可用", 1, 1);
  }
  // heading marker
  fill(cx - 3, cy - r - 6, 7, 2, C_RED);
  line(cx - 3, cy - r - 5, cx, cy - r - 1, C_RED, 1); line(cx + 3, cy - r - 5, cx, cy - r - 1, C_RED, 1);
  // right column
  int x = 146;
  drawText(x, 40, mmxF10, C_DIM, "磁航向（相对磁北）");
  {
    char b[24];
    if (haveHeading) snprintf(b, sizeof(b), "%05.1f°", g_imu.yaw); else snprintf(b, sizeof(b), "---.-°");
    drawText(x, 56, mmxF12, C_TX, b, 0, 1, 2);
  }
  drawText(x, 76, mmxF10, C_DIM, "真航向（已加磁偏角）");
  {
    char b[24];
    if (haveHeading) snprintf(b, sizeof(b), "%05.1f°  (%+.1f°)", g_imu.heading, g_cfg.declination); else snprintf(b, sizeof(b), "---.-°");
    drawText(x, 90, mmxF12, C_ACC, b);
  }
  bool magIssue = (!g_imu.hasMag && !g_imu.sim) || g_imu.magAnomaly || s_magAnomDemo;
  std::string pill;
  if (!g_imu.hasMag && !g_imu.sim) pill = "无磁力计 / Lite";
  else if (magIssue) pill = "磁异常 · 远离金属";
  else pill = g_imu.sim ? "SIM 演示 · 9轴" : "BMM150 磁力计 · 正常";
  drawPill(x, 100, pill, magIssue ? C_WARN : C_AREA, magIssue ? C_BG : C_ACC, 13);
  // level bubble
  int bx = 282, by = 113, br = 18;
  circle(bx, by, br, C_LINE); circle(bx, by, br - 1, C_LINE);
  hline(bx - br + 4, by, 2 * (br - 4), C_LINE); vline(bx, by - br + 4, 2 * (br - 4), C_LINE);
  float offx = std::max(-1.0f, std::min(1.0f, -g_imu.roll / 20.0f)) * (br - 6);
  float offy = std::max(-1.0f, std::min(1.0f, g_imu.pitch / 20.0f)) * (br - 6);
  bool level = fabsf(g_imu.roll) < 2 && fabsf(g_imu.pitch) < 2;
  fillCircle(bx + (int)lroundf(offx), by + (int)lroundf(offy), 3, level ? C_ACC : C_WARN);
  drawText(bx, by + br + 8, mmxF10, C_DIM2, "水平仪", 1, 1);
  // declination note
  char note[96]; snprintf(note, sizeof(note), "磁偏角 %+.1f° (广州) · 校准 %s", g_cfg.declination, imuCalibInfo().c_str());
  drawFooter("横滚 " + std::to_string((int)lroundf(g_imu.roll)) + "° · 俯仰 " + std::to_string((int)lroundf(g_imu.pitch)) + "°", "◀▶ 换页 · ESC 返回");
}

// ---------------------------------------------------------------- HUD (conformal AR, fighter style)
struct HudCtx {
  float roll, pitch, heading;   // deg; heading true (north=0), pitch nose-up positive, roll right-wing-down positive
  bool haveHeading;
  float fwdX, fwdY;             // px per unit tangent, horizontal / vertical (matches the camera FOV)
  float cx, cy;
  uint16_t col;
};

static bool hudProject(const HudCtx& h, float hdgDeg, float elevDeg, float& sx, float& sy) {
  float hd = hdgDeg * 3.14159265f / 180.0f, e = elevDeg * 3.14159265f / 180.0f;
  float nx = cosf(hd) * cosf(e), ny = sinf(hd) * cosf(e), nz = -sinf(e);   // NED
  float cps = cosf(h.pitch * 3.14159f / 180.0f), sps = sinf(h.pitch * 3.14159f / 180.0f);
  float crl = cosf(h.roll * 3.14159f / 180.0f), srl = sinf(h.roll * 3.14159f / 180.0f);
  float cyw = cosf(h.heading * 3.14159f / 180.0f), syw = sinf(h.heading * 3.14159f / 180.0f);
  float bx = cyw * cps * nx + syw * cps * ny - sps * nz;
  float by = (cyw * sps * srl - syw * crl) * nx + (syw * sps * srl + cyw * crl) * ny + cps * srl * nz;
  float bz = (cyw * sps * crl + syw * srl) * nx + (syw * sps * crl - cyw * srl) * ny + cps * crl * nz;
  if (bx < 0.10f) return false;              // behind / too oblique for boresight projection
  sx = h.cx + h.fwdX * (by / bx);
  sy = h.cy + h.fwdY * (bz / bx);
  return true;
}

#define HUD_Y0 34
#define HUD_Y1 145

// clip a segment against the ladder viewport (two horizontal planes)
static bool hudClipY(float& x0, float& y0, float& x1, float& y1) {
  const float lo = (float)HUD_Y0, hi = (float)HUD_Y1;
  const float dy = y1 - y0, dx = x1 - x0;
  float t0 = 0.0f, t1 = 1.0f;
  if (fabsf(dy) < 1e-6f) {
    if (y0 < lo || y0 > hi) return false;
  } else {
    float ta = (lo - y0) / dy, tb = (hi - y0) / dy;
    if (ta > tb) std::swap(ta, tb);
    if (ta > t0) t0 = ta;
    if (tb < t1) t1 = tb;
    if (t0 > t1) return false;
  }
  float ax = x0 + dx * t0, ay = y0 + dy * t0;
  float bx = x0 + dx * t1, by = y0 + dy * t1;
  x0 = ax; y0 = ay; x1 = bx; y1 = by;
  return true;
}

static void hudSeg(const HudCtx& h, float elev, float a0, float a1, uint16_t c, int thick) {
  bool have = false; float px0 = 0, py0 = 0;
  for (float a = a0; a <= a1 + 1e-4f; a += 0.5f) {
    float sx, sy;
    if (hudProject(h, h.heading + a, elev, sx, sy)) {
      if (have && sx > -80 && sx < SCR_W + 80) {
        float x0 = px0, y0 = py0, x1 = sx, y1 = sy;
        if (hudClipY(x0, y0, x1, y1)) line((int)lroundf(x0), (int)lroundf(y0), (int)lroundf(x1), (int)lroundf(y1), c, thick);
      }
      have = true; px0 = sx; py0 = sy;
    } else have = false;
  }
}

static void hudTag(int x, int y, const char* s, uint16_t col, int align) {
  int w = textW(mmxF10, s);
  int x0 = (align == 1) ? x - w / 2 : (align == 2 ? x - w : x);
  if (gfxAlpha() < 255) dimRect(x0 - 2, y - 6, w + 4, 12, 46);
  drawText(x, y, mmxF10, col, s, align, 1);
}

static void hudField(int x, int y, const char* k, const std::string& v, uint16_t ck, uint16_t cv, int align) {
  int wk = textW(mmxF10, k), wv = textW(mmxF10, v);
  int total = wk + 4 + wv;
  int x0 = (align == 2) ? x - total : x;
  if (gfxAlpha() < 255) dimRect(x0 - 3, y - 6, total + 6, 12, 46);
  drawText(x0, y, mmxF10, ck, k, 0, 1);
  drawText(x0 + wk + 4, y, mmxF10, cv, v, 0, 1);
}

struct HudPal { uint16_t c, m, d, w; };
static HudPal hudPalette() {
  const int t = g_cfg.camGrade;
  if (t == 2) return {RGB565(196, 255, 200), RGB565(120, 226, 150), RGB565(44, 120, 72), RGB565(255, 96, 72)};   // NVG green
  if (t == 3) return {RGB565(214, 236, 255), RGB565(140, 186, 238), RGB565(52, 96, 140), RGB565(255, 96, 72)};   // LLLTV blue
  if (t == 4) return {RGB565(255, 255, 250), RGB565(198, 202, 196), RGB565(110, 114, 110), RGB565(255, 96, 72)}; // white hot
  if (t == 1) return {RGB565(255, 222, 138), RGB565(226, 172, 68), RGB565(132, 92, 26), RGB565(255, 96, 72)};   // amber
  // default combiner: P43 green (the classic fighter HUD glow); amber is the alternative ink
  if (!g_cfg.hudColor) return {RGB565(150, 255, 168), RGB565(78, 200, 118), RGB565(32, 104, 60), RGB565(255, 96, 72)};
  return {RGB565(255, 196, 78), RGB565(206, 142, 42), RGB565(112, 76, 22), RGB565(255, 96, 72)};
}
const char* camThemeName(int t) {
  switch (t) {
    case 1: return "琥珀 AMBER";
    case 2: return "夜视 NVG";
    case 3: return "冷蓝 LLLTV";
    case 4: return "白热 WHT";
    default: return "自然 COLOR";
  }
}
static const char* camThemeTag() {
  switch (g_cfg.camGrade) {
    case 1: return "AR AMB";
    case 2: return "AR NVG";
    case 3: return "AR LLL";
    case 4: return "AR WHT";
    default: return "AR CAM";
  }
}

static const char* hudFovName() {
  if (g_cfg.camFov == 0) return "STD";
  if (g_cfg.camFov == 2) return "NAT";
  return "WIDE";
}

static void drawHud() {
  const bool camOn = camEnabled() && camHasFrame();
  if (camOn) {
    camDrawDimmed(g_cfg.camGrade == 0 ? 0 : 34);  // mono film is backed off a touch so the HUD stays on top
    // soft top/bottom scrim, like the shaded edges of a combiner: keeps text legible on a bright sky
    for (int y = 0; y < 26; y++) dimRect(0, y, SCR_W, 1, (26 - y) * 6);
    for (int y = 0; y < 26; y++) dimRect(0, SCR_H - 26 + y, SCR_W, 1, y * 6);
  } else fill(0, 0, SCR_W, SCR_H, RGB565(4, 7, 10));

  const HudPal hp = hudPalette();
  const uint16_t c = hp.c, cm = hp.m, cd = hp.d, cw = hp.w;
  // translucent combiner: symbols sit on top of the live image instead of hiding it
  const int A_MAIN = camOn ? 200 : 255;
  const int A_TXT = camOn ? 232 : 255;
  const int A_FAINT = camOn ? 152 : 255;

  const float roll = g_imu.roll + s_rollBias;
  const float pitch = g_imu.pitch + s_pitchBias;
  const bool haveH = !isnan(g_imu.heading) && (g_imu.sim || g_imu.hasMag) && !s_magAnomDemo && !g_imu.magAnomaly;
  const float hdg = haveH ? g_imu.heading : (isnan(g_imu.yaw) ? 0.0f : g_imu.yaw);

  HudCtx h;
  h.roll = roll; h.pitch = pitch; h.heading = hdg; h.haveHeading = haveH;
  h.fwdX = 265.0f;
  h.fwdY = (g_cfg.camFov == 0) ? 273.0f : (g_cfg.camFov == 2 ? 200.0f : 187.0f);
  h.cx = 160.0f; h.cy = 88.0f; h.col = c;

  if (!(g_imu.hasImu || g_imu.sim)) {
    roundRectFill(60, 68, 200, 34, 5, RGB565(20, 16, 8));
    roundRect(60, 68, 200, 34, 5, c);
    drawText(160, 79, mmxF10, c, "未检测到 IMU 姿态数据", 1, 1);
    drawText(160, 92, mmxF10, cd, "HUD 需要 BMI270（Lite 无 IMU）", 1, 1);
    return;
  }

  gfxSetAlpha(A_MAIN);
  gfxSetShadow(camOn ? 128 : 0);   // translucent ink + dark outline = readable over a bright sky

  // ---------------------------------------------------------------- heading tape (top)
  {
    const int ty = 19;
    const float s = 2.25f;
    hline(30, ty, 260, cd);
    int base = ((int)floorf(hdg / 5.0f)) * 5 - 40;
    for (int hh = base; hh <= base + 80; hh += 5) {
      float d = (float)hh - hdg;
      if (d < -41.0f || d > 41.0f) continue;
      int x = 160 + (int)lroundf(d * s);
      if (x < 32 || x > 288) continue;
      int hn = ((hh % 360) + 360) % 360;
      int len = (hn % 30 == 0) ? 6 : (hn % 10 == 0 ? 4 : 2);
      vline(x, ty - len, len, (hn % 30 == 0) ? c : cm);
      if (hn % 30 == 0) {
        char b[8];
        if (hn == 0) snprintf(b, sizeof(b), "N");
        else if (hn == 90) snprintf(b, sizeof(b), "E");
        else if (hn == 180) snprintf(b, sizeof(b), "S");
        else if (hn == 270) snprintf(b, sizeof(b), "W");
        else snprintf(b, sizeof(b), "%02d", hn / 10);
        drawText(x, ty - len - 5, mmxF10, c, b, 1, 1);
      }
    }
    // fixed caret under the tape marks the current heading
    line(157, ty + 4, 160, ty + 1, c, 2);
    line(163, ty + 4, 160, ty + 1, c, 2);
  }

  // ---------------------------------------------------------------- bank scale
  {
    const int by = 31;
    hline(26, by, 268, cd);
    for (int a = -60; a <= 60; a += 10) {
      int x = 160 + (int)lroundf(a * 2.2f);
      int len = (a % 30 == 0) ? 5 : 3;
      vline(x, by + 1, len, (a % 30 == 0) ? c : cm);
    }
    int px_ = 160 + (int)lroundf(std::max(-62.0f, std::min(62.0f, roll)) * 2.2f);
    line(px_ - 4, by - 4, px_, by - 1, c, 2);
    line(px_ + 4, by - 4, px_, by - 1, c, 2);
  }

  // ---------------------------------------------------------------- conformal pitch ladder
  for (int E = -30; E <= 30; E += 5) {
    if (E == 0) {
      hudSeg(h, 0.0f, -120.0f, 120.0f, c, 2);
      // horizon end ticks (point up, like a real combiner)
      float x0, y0, x1, y1;
      if (hudProject(h, hdg - 26.0f, 0.0f, x0, y0) && hudProject(h, hdg - 26.0f, 1.8f, x1, y1)) line((int)lroundf(x0), (int)lroundf(y0), (int)lroundf(x1), (int)lroundf(y1), c, 2);
      if (hudProject(h, hdg + 26.0f, 0.0f, x0, y0) && hudProject(h, hdg + 26.0f, 1.8f, x1, y1)) line((int)lroundf(x0), (int)lroundf(y0), (int)lroundf(x1), (int)lroundf(y1), c, 2);
    } else if (E > 0) {
      hudSeg(h, (float)E, -14.0f, -3.4f, c, 2);
      hudSeg(h, (float)E, 3.4f, 14.0f, c, 2);
      float x0, y0, x1, y1;
      for (int sgn = -1; sgn <= 1; sgn += 2) {
        if (hudProject(h, hdg + sgn * 14.0f, (float)E, x0, y0) && hudProject(h, hdg + sgn * 14.0f, (float)E - 1.3f, x1, y1))
          line((int)lroundf(x0), (int)lroundf(y0), (int)lroundf(x1), (int)lroundf(y1), c, 2);
      }
    } else {
      for (float a = -12.0f; a < 11.0f; a += 4.0f) hudSeg(h, (float)E, a, a + 2.4f, cm, 1);
      float x0, y0, x1, y1;
      for (int sgn = -1; sgn <= 1; sgn += 2) {
        if (hudProject(h, hdg + sgn * 12.0f, (float)E, x0, y0) && hudProject(h, hdg + sgn * 12.0f, (float)E + 1.2f, x1, y1))
          line((int)lroundf(x0), (int)lroundf(y0), (int)lroundf(x1), (int)lroundf(y1), cm);
      }
    }
    if (E != 0) {
      float lx, ly;
      if (hudProject(h, hdg + 16.5f, (float)E, lx, ly) && ly > HUD_Y0 && ly < HUD_Y1 && lx > 24 && lx < 300) {
        char b[8]; snprintf(b, sizeof(b), "%d", E);
        hudTag((int)lroundf(lx), (int)lroundf(ly), b, E > 0 ? c : cm, 0);
      }
    }
  }

  // ---------------------------------------------------------------- north marker on the horizon
  if (haveH) {
    float nx, ny;
    if (hudProject(h, 0.0f, 0.0f, nx, ny) && nx > 12 && nx < SCR_W - 12 && ny > HUD_Y0 + 4 && ny < HUD_Y1 - 4)
      drawText((int)lroundf(nx), (int)lroundf(ny) - 8, mmxF10, cd, "N", 1, 1);
  }

  // ---------------------------------------------------------------- waterline (fixed aircraft reference)
  {
    int cx = (int)h.cx, cy = (int)h.cy;
    line(cx - 46, cy + 3, cx - 40, cy + 1, c, 2); line(cx - 40, cy + 1, cx - 15, cy + 1, c, 2); line(cx - 15, cy + 1, cx - 15, cy + 6, c, 2);
    line(cx + 46, cy + 3, cx + 40, cy + 1, c, 2); line(cx + 40, cy + 1, cx + 15, cy + 1, c, 2); line(cx + 15, cy + 1, cx + 15, cy + 6, c, 2);
    fillCircle(cx, cy, 1, c);
  }

  // ---------------------------------------------------------------- data blocks
  gfxSetAlpha(A_TXT);
  {
    char b[24];
    snprintf(b, sizeof(b), "%.2f", g_imu.gforce);
    hudField(6, 44, "G", b, cd, g_imu.gforce > 2.5f ? cw : c, 0);
    snprintf(b, sizeof(b), "%+.2f", g_imu.vspeed);
    hudField(6, 58, "VS", b, cd, c, 0);
    snprintf(b, sizeof(b), "%+.1f", g_imu.slip);
    hudField(6, 72, "SLP", b, cd, c, 0);

    snprintf(b, sizeof(b), "%03d", ((int)lroundf(hdg)) % 360);
    hudField(316, 44, "HDG", b, cd, haveH ? c : cw, 2);
    snprintf(b, sizeof(b), "%d", (int)lroundf(g_imu.magField));
    hudField(316, 58, "MAG", b, cd, g_imu.magAnomaly ? cw : c, 2);
    hudField(316, 72, "FOV", hudFovName(), cd, c, 2);
  }

  // ---------------------------------------------------------------- combiner frame brackets
  gfxSetAlpha(A_FAINT);
  {
    const int L = 11, m = 2;
    line(m, m, m + L, m, cm); line(m, m, m, m + L, cm);
    line(SCR_W - 1 - m, m, SCR_W - 1 - m - L, m, cm); line(SCR_W - 1 - m, m, SCR_W - 1 - m, m + L, cm);
    line(m, SCR_H - 1 - m, m + L, SCR_H - 1 - m, cm); line(m, SCR_H - 1 - m, m, SCR_H - 1 - m - L, cm);
    line(SCR_W - 1 - m, SCR_H - 1 - m, SCR_W - 1 - m - L, SCR_H - 1 - m, cm); line(SCR_W - 1 - m, SCR_H - 1 - m, SCR_W - 1 - m, SCR_H - 1 - m - L, cm);
  }

  // ---------------------------------------------------------------- status corners
  gfxSetAlpha(A_TXT);
  {
    if (g_imu.sim) hudTag(6, 6, "SIM 9轴", cw, 0);
    else if (camOn) hudTag(6, 6, camThemeTag(), c, 0);
    else hudTag(6, 6, "AR OFF", cd, 0);
    if (camOn && camFps() >= 0.5f) {
      char b[16]; snprintf(b, sizeof(b), "%.0ffps", camFps());
      drawText(6, 20, mmxF10, cd, b);
    }
    char b[16];
    if (g_ecoProbe.hasBat) snprintf(b, sizeof(b), "%d%%", g_ecoProbe.batPct); else snprintf(b, sizeof(b), "--");
    hudTag(314, 6, b, g_ecoProbe.hasBat && g_ecoProbe.batPct < 15 ? cw : cm, 2);
  }

  // ---------------------------------------------------------------- bottom: pitch / roll digits, slip ball
  gfxSetAlpha(A_MAIN);
  {
    char b[16];
    snprintf(b, sizeof(b), "%+03d", (int)lroundf(pitch));
    hudField(6, 156, "P", b, cd, c, 0);
    snprintf(b, sizeof(b), "%+03d", (int)lroundf(roll));
    hudField(314, 156, "R", b, cd, c, 2);
    // slip / skid ball
    int sby = 149;
    roundRect(146, sby, 28, 9, 4, cm);
    vline(160, sby + 1, 7, cm);
    int off = (int)lroundf(std::max(-9.0f, std::min(9.0f, -g_imu.slip * 12.0f)));
    fillCircle(160 + off, sby + 4, 3, c);
    drawText(160, 163, mmxF10, cd, "C 镜头 · F 视野 · G 影调", 1, 1);
  }

  gfxSetAlpha(255);
  gfxSetShadow(0);

  // ---------------------------------------------------------------- warnings
  if (!haveH || g_imu.magAnomaly || s_magAnomDemo) {
    const char* msg = (!g_imu.hasMag && !g_imu.sim) ? "无磁力计 · 航向相对" : (s_magAnomDemo || g_imu.magAnomaly ? "磁异常 · 航向不可靠" : "航向相对值");
    int w = textW(mmxF10, msg) + 12;
    roundRectFill((SCR_W - w) / 2, 104, w, 15, 3, RGB565(24, 10, 6));
    roundRect((SCR_W - w) / 2, 104, w, 15, 3, cw);
    drawText(SCR_W / 2, 111, mmxF10, cw, msg, 1, 1);
  }
}

// ---------------------------------------------------------------- Attitude (simple artificial horizon)
static void drawAttitude() {
  drawTopbar("传感器 · 姿态");
  drawImuTabs(SUB_ATT);
  int x0 = 4, y0 = 34, w = 122, h = 100, cx = x0 + w / 2, cy = y0 + h / 2;
  // simple pixel-based artificial horizon clipped to box
  float roll = g_imu.roll, pitch = g_imu.pitch;
  float r = roll * 3.14159f / 180.0f, cr = cosf(r), sr = sinf(r);
  uint16_t sky = RGB565(28, 72, 116), gnd = RGB565(84, 60, 34), hor = C_TX;
  for (int y = y0; y < y0 + h; y++) for (int x = x0; x < x0 + w; x++) {
    float dx = (float)(x - cx), dy = (float)(y - cy);
    // rotate by roll to find level-frame y; positive pitch (nose up) moves horizon down on screen
    float yy = -sr * dx + cr * dy; // + = down in level frame
    float hy = pitch * 2.2f;       // horizon offset (px) below center when nose up
    px(x, y, yy > hy ? gnd : sky);
  }
  // horizon line clipped by box
  for (int x = x0; x < x0 + w; x++) {
    float dx = (float)(x - cx);
    float y = cy + pitch * 2.2f + tanf(r) * dx;
    if (y >= y0 && y < y0 + h) px(x, (int)lroundf(y), hor);
    if (y + 1 >= y0 && y + 1 < y0 + h) px(x, (int)lroundf(y) + 1, hor);
  }
  // pitch ladder marks
  for (int p = -20; p <= 20; p += 10) {
    if (p == 0) continue;
    float yy = cy + (pitch - p) * 2.2f;
    if (yy < y0 + 4 || yy > y0 + h - 4) continue;
    for (int dx = -12; dx <= 12; dx++) {
      float x = cx + dx * cr - (yy - cy) * sr;
      float y = cy + (yy - cy) * cr + dx * sr;
      if (x >= x0 && x < x0 + w && y >= y0 && y < y0 + h) px((int)lroundf(x), (int)lroundf(y), hor);
    }
  }
  // fixed aircraft symbol
  uint16_t ac = C_WARN;
  hline(cx - 22, cy, 14, ac); hline(cx + 9, cy, 14, ac); vline(cx - 9, cy, 4, ac); vline(cx + 9, cy, 4, ac); fillCircle(cx, cy, 1, ac);
  rect(x0, y0, w, h, C_LINE);
  // right data
  int rx = 134;
  struct Row { const char* k; std::string v; uint16_t c; };
  char b[40];
  Row rows[6];
  rows[0] = {"横滚 ROLL", (snprintf(b, sizeof(b), "%+.1f°", roll), std::string(b)), fabsf(roll) > 30 ? C_WARN : C_TX};
  rows[1] = {"俯仰 PITCH", (snprintf(b, sizeof(b), "%+.1f°", pitch), std::string(b)), C_TX};
  rows[2] = {"磁航向 YAW", isnan(g_imu.yaw) ? std::string("—") : (snprintf(b, sizeof(b), "%05.1f°", g_imu.yaw), std::string(b)), C_TX};
  rows[3] = {"真航向 HDG", isnan(g_imu.heading) ? std::string("—") : (snprintf(b, sizeof(b), "%05.1f°", g_imu.heading), std::string(b)), C_ACC};
  rows[4] = {"合加速度 |a|", (snprintf(b, sizeof(b), "%.3fg", g_imu.gforce), std::string(b)), C_TX};
  rows[5] = {"磁感应 |B|", g_imu.hasMag || g_imu.sim ? (snprintf(b, sizeof(b), "%.1fµT", g_imu.magField), std::string(b)) : std::string("—"), g_imu.magAnomaly ? C_WARN : C_TX};
  for (int i = 0; i < 6; i++) {
    int yy = 44 + i * 17;
    drawText(rx, yy, mmxF10, C_DIM, rows[i].k);
    drawText(316, yy, mmxF10, rows[i].c, rows[i].v, 2, 1);
  }
  drawFooter(g_imu.sim ? "SIM 演示数据" : (g_imu.hasMag ? "6轴姿态 Mahony · 磁航向独立" : "6轴姿态 · 无磁力计"), "◀▶ 换页 · ESC 返回");
}

// ---------------------------------------------------------------- Calibration wizard
static void drawCalib() {
  drawTopbar("传感器 · 校准");
  drawImuTabs(SUB_CAL);
  int step = calStep();
  const char* names[3] = {"① 陀螺零偏（静置）", "② 加速度计（6面翻转）", "③ 磁力计（画 8 字）"};
  const char* descs[3] = {"把设备平放在桌面，保持静止 3 秒", "依次朝上/下/左/右/前/后缓慢翻转 4 秒", "手持缓慢画“8”字并转动 4 秒，远离金属"};
  for (int i = 0; i < 3; i++) {
    int y = 34 + i * 31;
    bool cur = (step == i);
    bool done = (step > i) || step == 3;
    roundRectFill(4, y, SCR_W - 8, 30, 4, cur ? C_AREA : C_CARD);
    if (cur) roundRect(4, y, SCR_W - 8, 30, 4, C_ACC);
    drawText(10, y + 8, mmxF12, done ? C_ACC : (cur ? C_TX : C_DIM), names[i]);
    drawText(10, y + 21, mmxF10, C_DIM2, truncText(mmxF10, descs[i], 190));
    if (done && step != 3) drawText(310, y + 8, mmxF12, C_ACC, "✓", 2, 1);
    if (cur) {
      drawBar(212, y + 19, 88, 4, calProgress(), C_ACC, C_LINE);
      char pb[16]; snprintf(pb, sizeof(pb), "%d%%", (int)lroundf(calProgress() * 100));
      drawText(310, y + 21, mmxF10, C_TX, pb, 2, 1);
    }
  }
  std::string st;
  if (step == -1) st = "待开始 · 按 ENTER 开始三步校准";
  else if (step >= 3) st = "✓ 校准完成并已保存 imu_cal.json";
  else st = std::string("进行中 · 步骤 ") + std::to_string(step + 1) + "/3";
  drawText(6, 134, mmxF10, step >= 3 ? C_ACC : C_TX, st);
  drawFooter(imuCalibInfo(), (step >= 0 && step < 3) ? "ESC 取消" : "ENTER 开始/重做 · ESC 返回");
}

// ---------------------------------------------------------------- Gesture settings
static void drawGesture() {
  drawTopbar("传感器 · 手势");
  drawImuTabs(SUB_GEST);
  const char* names[5] = {"摇一摇切主题", "抬起唤醒", "翻转静音", "双击确认", "倾斜滚动"};
  const char* descs[5] = {"仅首页 · 双确认防误触", "规划中（未实现）", "规划中（未实现）", "规划中（未实现）", "规划中（未实现）"};
  for (int i = 0; i < 5; i++) {
    int y = 36 + i * 23;
    bool sel = (i == s_gestSel);
    roundRectFill(4, y, SCR_W - 8, 21, 4, sel ? C_AREA : C_CARD);
    if (sel) roundRect(4, y, SCR_W - 8, 21, 4, C_ACC);
    drawText(10, y + 11, mmxF12, sel ? C_TX : C_DIM, names[i]);
    drawText(130, y + 11, mmxF10, C_DIM2, descs[i]);
    bool on = (i == 0) ? g_cfg.shakeEnabled : s_gestureOn[i];
    if (i == 0) drawPill(268, y + 4, on ? "ON" : "OFF", on ? C_ACC : C_CARD, on ? C_BG : C_DIM, 13);
    else drawPill(256, y + 4, "规划中", C_CARD, C_DIM2, 13);
  }
  drawFooter("仅首页生效 · 双确认防误触", "▲▼ 选择 · ENTER 开关");
  (void)0;
}

// ---------------------------------------------------------------- ECO-Zero
static void drawEco() {
  drawTopbar("ECO-Zero 节能");
  const char* names[5] = {"ACTIVE", "ECO", "DOZE", "HIBERNATE", "SUSPEND"};
  char s0[48], s1[48], s2[48];
  snprintf(s0, sizeof(s0), "背光 %d%% · 全速", g_cfg.brightness);
  snprintf(s1, sizeof(s1), "背光 %d%% · 降亮", g_cfg.brightness * 45 / 100);
  snprintf(s2, sizeof(s2), "背光关 · %ds 空闲", g_cfg.ecoIdleSec);
  const char* subs[5] = {s0, s1, s2, "背光关 · 23-07 点", "本机不支持挂起"};
  int y0 = 20;
  for (int i = 0; i < 5; i++) {
    int y = y0 + i * 25;
    bool cur = (g_ecoState == i);
    roundRectFill(4, y, 150, 23, 4, cur ? C_AREA : C_CARD);
    if (cur) { roundRect(4, y, 150, 23, 4, C_ACC); fill(4, y + 4, 2, 15, C_ACC); }
    fillCircle(14, y + 11, 3, cur ? C_ACC : C_DOT);
    drawText(22, y + 8, mmxF10, cur ? C_TX : C_DIM, names[i]);
    drawText(22, y + 17, mmxF10, C_DIM2, subs[i]);
  }
  // right info
  int rx = 160, rw = 156;
  roundRectFill(rx, 20, rw, 58, 4, C_CARD);
  drawText(rx + 8, 30, mmxF12, C_ACC, std::string("当前 ") + ecoStateName(g_ecoState));
  drawText(rx + 8, 43, mmxF10, C_DIM, std::string("节能 ") + (g_ecoEnabled ? "开" : "关") + " · 背光 " + std::to_string(g_ecoProbe.blMax > 0 ? g_ecoProbe.blCur * 100 / g_ecoProbe.blMax : 0) + "%");
  drawText(rx + 8, 55, mmxF10, C_DIM, truncText(mmxF10, ecoProbeSummary(), rw - 16));
  {
    char bb[96];
    if (g_ecoProbe.hasBat) snprintf(bb, sizeof(bb), "电池 %d%% %.2fV %+.0fmA %.0f°C", g_ecoProbe.batPct, g_ecoProbe.batVoltV, g_ecoProbe.batCurMa, g_ecoProbe.cpuTempC);
    else snprintf(bb, sizeof(bb), "电池未探测到 %.0f°C", g_ecoProbe.cpuTempC);
    drawText(rx + 8, 68, mmxF10, C_DIM2, truncText(mmxF10, bb, rw - 16));
  }
  roundRectFill(rx, 81, rw, 53, 4, C_CARD);
  drawText(rx + 8, 90, mmxF10, C_TX, "策略（2.5s 防抖 · 任意键唤醒）");
  drawText(rx + 8, 102, mmxF10, C_DIM, std::string(std::to_string(g_cfg.ecoIdleSec) + "s 空闲 → DOZE 背光关"));
  drawText(rx + 8, 114, mmxF10, C_DIM, "按键/移动/AR/HUD 保持亮屏");
  drawText(rx + 8, 125, mmxF10, C_DIM2, "23:00–07:00 → HIBERNATE");
  drawFooter("Z 演示 · E 开关 · O 进入", g_ecoEnabled ? "ECO 已启用" : "ECO 已关闭");
}

// ---------------------------------------------------------------- System
static void drawSys() {
  drawTopbar("系统");
  int x = 4, w = 154;
  roundRectFill(x, 20, w, 126, 4, C_CARD);
  drawText(x + 8, 30, mmxF12, C_ACC, "设备");
  std::string ip = getLanIp();
  struct KV { const char* k; std::string v; };
  std::string ssid = wifiUp() ? (wifiSsid().empty() ? std::string("已连接") : wifiSsid()) : std::string("未连接");
  KV kv1[6] = {
    {"WiFi", ssid},
    {"IP", ip.empty() ? "未联网" : ip},
    {"版本", std::string("MMX-Zero ") + MMX_VERSION},
    {"电池", g_ecoProbe.hasBat ? (std::to_string(g_ecoProbe.batPct) + "% " + g_ecoProbe.batStatus) : "未探测到"},
    {"屏幕", "320×170 RGB565"},
    {"RTC", g_ecoProbe.rtcName.empty() ? std::string("未探测到") : std::string("RX8130CE") + (g_ecoProbe.hasWake ? " 闹钟" : "")},
  };
  for (int i = 0; i < 6; i++) {
    int yy = 46 + i * 16;
    drawText(x + 8, yy, mmxF10, C_DIM2, kv1[i].k);
    drawText(x + w - 8, yy, mmxF10, C_TX, truncText(mmxF10, kv1[i].v, 100), 2, 1);
  }
  int rx = 162, rw = 154;
  roundRectFill(rx, 20, rw, 126, 4, C_CARD);
  drawText(rx + 8, 30, mmxF12, C_ACC, "设置");
  KV kv2[6] = {
    {"主题", std::string(TH[g_themeIdx].name) + " (T)"},
    {"IMU", g_imu.sim ? "SIM 演示" : (g_imu.hasMag ? "BMI270+BMM150" : "BMI270")},
    {"摇一摇", g_cfg.shakeEnabled ? ([]() { char b[24]; snprintf(b, sizeof(b), "开 · %.1fg", g_cfg.shakeThresh); return std::string(b); })() : std::string("关")},
    {"ECO", g_ecoEnabled ? "开" : "关 (E)"},
    {"轮询", std::to_string(g_cfg.pollSec) + "s"},
    {"门户", std::string(wifiUp() ? "在线" : "离线") + " :" + std::to_string(portalPort()) + (portalRunning() ? "" : " !")},
  };
  for (int i = 0; i < 6; i++) {
    int yy = 46 + i * 16;
    drawText(rx + 8, yy, mmxF10, C_DIM2, kv2[i].k);
    drawText(rx + rw - 8, yy, mmxF10, C_TX, truncText(mmxF10, kv2[i].v, 100), 2, 1);
  }
  {
    char fb[96];
    snprintf(fb, sizeof(fb), "HW %s · %s", g_ecoProbe.hwId.empty() ? "?" : g_ecoProbe.hwId.c_str(),
             g_imu.sim ? "IMU SIM" : (g_imu.hasMag ? "BMI270+BMM150" : "BMI270"));
    drawFooter(fb, "I 传感器 · W 门户 · 1-6");
  }
}

// ---------------------------------------------------------------- Portal
static void drawPortal() {
  drawTopbar("Web 门户");
  roundRectFill(4, 20, SCR_W - 8, 40, 4, C_CARD);
  std::string url = portalUrl();
  drawText(160, 32, mmxF12, C_ACC, truncText(mmxF12, url, 300), 1, 1);
  std::string wtxt = !portalRunning() ? std::string("门户未启动（端口被占用？）")
                    : (wifiUp() ? (std::string("WiFi ") + (wifiSsid().empty() ? "已连接" : wifiSsid()) + " · 直接访问")
                                : std::string("WiFi 未连接 · 在系统设置里连接"));
  drawText(160, 48, mmxF10, wifiUp() ? C_DIM : C_WARN, truncText(mmxF10, wtxt, 300), 1, 1);
  roundRectFill(4, 64, SCR_W - 8, 58, 4, C_CARD);
  drawText(160, 76, mmxF10, C_DIM, "访问 PIN（每次启动随机）");
  drawText(160, 98, mmxF12, C_TX, portalPin(), 1, 1, 2);
  roundRectFill(4, 126, SCR_W - 8, 22, 4, C_CARD);
  drawText(10, 137, mmxF10, C_DIM2, "Zero 自带 WiFi 已联网 · 无需配网/热点 · 改完即刷新");
  drawFooter(wifiUp() ? ("已联网 " + (wifiSsid().empty() ? std::string("STA") : wifiSsid())) : std::string("WiFi 未连接"), "ESC 返回 · W / TAB 离开");
}

// ---------------------------------------------------------------- Theme overlay
static void drawThemeOverlay() {
  dimRect(0, 0, SCR_W, SCR_H, 150);
  drawText(160, 16, mmxF12, C_TX, "主题（1-6 直选 · T 循环）", 1, 1);
  for (int i = 0; i < 6; i++) {
    int col = i % 2, row = i / 2;
    int x = 8 + col * 154, y = 30 + row * 36, w = 148, h = 32;
    const ThemePalette& p = TH[i];
    bool sel = (i == s_themeSel), cur = (i == g_themeIdx);
    fill(x, y, w, h, p.bg);
    fill(x, y, w, 2, p.acc);
    rect(x, y, w, h, sel ? p.acc : p.line);
    if (sel) rect(x + 1, y + 1, w - 2, h - 2, p.tx);
    drawText(x + 8, y + 12, mmxF12, p.tx, p.name);
    drawText(x + 8, y + 25, mmxF10, cur ? p.acc : p.dim, cur ? "当前使用中" : std::string("主题 ") + std::to_string(i + 1));
    // swatches
    fillCircle(x + w - 44, y + 12, 4, p.acc); fillCircle(x + w - 30, y + 12, 4, p.blue); fillCircle(x + w - 16, y + 12, 4, p.warn);
  }
  drawText(160, 142, mmxF10, C_DIM, "▲▼◀▶ 选择 · ENTER 应用 · ESC 取消", 1, 1);
}

// ---------------------------------------------------------------- draw dispatcher
static void snapshot() {
  std::lock_guard<std::mutex> lk(g_dataMu);
  s_snap.acc = g_accSt; s_snap.stk = g_stk; s_snap.cfgAcc = g_cfg.accounts; s_snap.cfgStk = g_cfg.stocks;
}

void uiDraw(double nowF) {
  s_now = nowF;
  g_themeIdx = std::max(0, std::min(5, g_cfg.theme - 1));
  snapshot();
  fill(0, 0, SCR_W, SCR_H, C_BG);
  switch (s_screen) {
    case SCR_HOME: drawHome(); break;
    case SCR_ACCOUNTS: drawAccounts(); break;
    case SCR_ACCOUNT: drawAccountDetail(); break;
    case SCR_STOCKS: drawStocks(); break;
    case SCR_STOCK: drawStockDetail(); break;
    case SCR_IMU:
      if (s_imuSub == SUB_LIVE) drawImuLive();
      else if (s_imuSub == SUB_COMPASS) drawCompass();
      else if (s_imuSub == SUB_HUD) drawHud();
      else if (s_imuSub == SUB_ATT) drawAttitude();
      else if (s_imuSub == SUB_CAL) drawCalib();
      else drawGesture();
      break;
    case SCR_ECO: drawEco(); break;
    case SCR_SYS: drawSys(); break;
    case SCR_PORTAL: drawPortal(); break;
    case SCR_THEME_OVERLAY: drawSys(); dimRect(0, 0, SCR_W, SCR_H, 110); drawThemeOverlay(); break;
  }
  if (s_screen != SCR_IMU || s_imuSub != SUB_HUD) drawToast();
}

// ---------------------------------------------------------------- input
static void adjust(int dir) {
  if (s_screen == SCR_ACCOUNTS && !s_snap.acc.empty()) { s_accSel = std::max(0, std::min((int)s_snap.acc.size() - 1, s_accSel + dir)); }
  else if (s_screen == SCR_ACCOUNT && !s_snap.acc.empty()) { s_accSel = (s_accSel + dir + (int)s_snap.acc.size()) % (int)s_snap.acc.size(); }
  else if (s_screen == SCR_STOCKS && !s_snap.stk.empty()) { s_stkSel = std::max(0, std::min((int)s_snap.stk.size() - 1, s_stkSel + dir)); }
  else if (s_screen == SCR_STOCK && !s_snap.stk.empty()) { s_stkSel = (s_stkSel + dir + (int)s_snap.stk.size()) % (int)s_snap.stk.size(); }
  else if (s_screen == SCR_IMU) { s_imuSub = (s_imuSub + dir + SUB_COUNT) % SUB_COUNT; }
  else if (s_screen == SCR_THEME_OVERLAY) {
    // grid 2 cols x 3 rows
    if (dir == 1) s_themeSel = (s_themeSel + 1) % 6;
    else if (dir == -1) s_themeSel = (s_themeSel + 5) % 6;
    else if (dir == -2) s_themeSel = (s_themeSel + 4) % 6; // up = two rows
    else if (dir == 2) s_themeSel = (s_themeSel + 2) % 6;
  }
}

void uiOnEsc() {
  switch (s_screen) {
    case SCR_THEME_OVERLAY: s_screen = SCR_SYS; break;
    case SCR_ACCOUNT: s_screen = SCR_ACCOUNTS; break;
    case SCR_STOCK: s_screen = SCR_STOCKS; break;
    case SCR_IMU:
      if (calStep() >= 0 && calStep() < 3) { calCancel(); uiToast("已取消校准"); }
      else if (s_imuSub != SUB_LIVE) s_imuSub = SUB_LIVE;
      else s_screen = SCR_HOME;
      break;
    case SCR_PORTAL: case SCR_ECO: case SCR_SYS: s_screen = SCR_HOME; break;
    case SCR_HOME: break; // long press exits
    default: s_screen = SCR_HOME; break;
  }
}

void uiOnKey(int code) {
  s_now = (double)nowMs() / 1000.0;
  if (code == KEY_TAB) {
    if (s_screen == SCR_THEME_OVERLAY) { s_screen = SCR_SYS; return; }
    gotoTab((tabOf(s_screen) + 1) % 6);
    return;
  }
  if (code == KEY_LEFT) { if (s_screen == SCR_THEME_OVERLAY) { s_themeSel = (s_themeSel + 4) % 6; } else if (s_screen == SCR_IMU) { s_imuSub = (s_imuSub + SUB_COUNT - 1) % SUB_COUNT; } else adjust(-1); return; }
  if (code == KEY_RIGHT) { if (s_screen == SCR_THEME_OVERLAY) { s_themeSel = (s_themeSel + 2) % 6; } else if (s_screen == SCR_IMU) { s_imuSub = (s_imuSub + 1) % SUB_COUNT; } else adjust(1); return; }
  if (code == KEY_UP) {
    if (s_screen == SCR_IMU && s_imuSub == SUB_GEST) { s_gestSel = (s_gestSel + 4) % 5; return; }
    if (s_screen == SCR_THEME_OVERLAY) { adjust(-2); return; }
    if (s_screen == SCR_IMU) { s_imuSub = (s_imuSub + SUB_COUNT - 1) % SUB_COUNT; return; }
    adjust(-1); return;
  }
  if (code == KEY_DOWN) {
    if (s_screen == SCR_IMU && s_imuSub == SUB_GEST) { s_gestSel = (s_gestSel + 1) % 5; return; }
    if (s_screen == SCR_THEME_OVERLAY) { adjust(2); return; }
    if (s_screen == SCR_IMU) { s_imuSub = (s_imuSub + 1) % SUB_COUNT; return; }
    adjust(1); return;
  }
  if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_SPACE) {
    switch (s_screen) {
      case SCR_HOME: s_screen = SCR_ACCOUNTS; break;
      case SCR_ACCOUNTS: if (!s_snap.acc.empty()) s_screen = SCR_ACCOUNT; break;
      case SCR_STOCKS: if (!s_snap.stk.empty()) s_screen = SCR_STOCK; break;
      case SCR_IMU:
        if (s_imuSub == SUB_CAL) {
          if (calStep() < 0 || calStep() >= 3) { calStart(); uiToast("校准开始 · 保持静置", 1500); }
        } else if (s_imuSub == SUB_GEST) {
          if (s_gestSel == 0) { g_cfg.shakeEnabled = !g_cfg.shakeEnabled; s_gestureOn[0] = g_cfg.shakeEnabled; saveConfig(); uiToast(g_cfg.shakeEnabled ? "摇一摇切主题: 开" : "摇一摇切主题: 关", 1200); }
          else uiToast("该手势尚未实现（规划中）", 1400);
        } else if (s_imuSub == SUB_LIVE) s_imuSub = SUB_COMPASS;
        break;
      case SCR_THEME_OVERLAY: cycleTheme(s_themeSel + 1, "应用"); s_screen = SCR_SYS; break;
      default: break;
    }
    return;
  }
  if (code == KEY_BACKSPACE) { uiOnEsc(); return; }
  // direct theme 1..6 anywhere
  if (code >= KEY_1 && code <= KEY_6) {
    int t = code - KEY_1 + 1;
    if (s_screen == SCR_THEME_OVERLAY) { s_themeSel = t - 1; return; }
    cycleTheme(t, "切换"); return;
  }
  switch (code) {
    case KEY_I: s_screen = SCR_IMU; s_imuSub = SUB_LIVE; break;
    case KEY_O: s_screen = SCR_ECO; break;
    case KEY_E: ecoSetEnabled(!g_ecoEnabled); saveConfig(); uiToast(g_ecoEnabled ? "ECO-Zero: 开" : "ECO-Zero: 关", 1400); break;
    case KEY_T: { int nt = g_cfg.theme % 6 + 1; cycleTheme(nt, "切换"); break; }
    case KEY_S: { int nt = g_cfg.theme % 6 + 1; cycleTheme(nt, "摇一摇 →"); break; }
    case KEY_R: g_fetchReq = true; uiToast("正在刷新额度与行情…", 1200); break;
    case KEY_Z: { int ns = ecoDemoCycle(); uiToast(std::string("ECO 演示 → ") + ecoStateName(ns), 1500); break; }
    case KEY_W: s_screen = SCR_PORTAL; break;
    case KEY_C: case KEY_H: {
      if (!camAvailable()) { uiToast("未找到 rpicam-vid（IMX219）", 1500); }
      else { bool en = camToggle(); uiToast(en ? "IMX219 AR 背景: 开" : "IMX219 AR 背景: 关", 1400); if (en) { s_screen = SCR_IMU; s_imuSub = SUB_HUD; } }
      break;
    }
    case KEY_M: s_magAnomDemo = !s_magAnomDemo; uiToast(s_magAnomDemo ? "磁异常演示: 开" : "磁异常演示: 关", 1400); break;
    case KEY_G: {
      g_cfg.camGrade = (g_cfg.camGrade + 1) % 5; saveConfig();
      uiToast(std::string("AR 影调: ") + camThemeName(g_cfg.camGrade), 1500);
      break;
    }
    case KEY_F: {
      g_cfg.camFov = (g_cfg.camFov + 1) % 3; saveConfig();
      uiToast(std::string("AR 视野: ") + (g_cfg.camFov == 0 ? "标准 STD(等比)" : g_cfg.camFov == 1 ? "广角 WIDE(全画幅)" : "自然 NAT"), 1500);
      break;
    }
    case KEY_B: s_rollBias = -(g_imu.roll + s_rollBias); s_pitchBias = -(g_imu.pitch + s_pitchBias); uiToast("已对地平：俯仰/横滚归零", 1500); break;
    case KEY_A: {
      // BMI270 is soldered at a fixed angle on CardputerZero; keep the hardware frame fixed.
      g_cfg.imuMount = 1; g_imu.mount = 1;
      uiToast(std::string("IMU 轴向固定: ") + imuMountLabel(1) + " (硬件贴装)", 1400);
      break;
    }
    case KEY_X: if (s_screen == SCR_HOME) s_screen = SCR_SYS; break;
    case KEY_Y: s_screen = SCR_THEME_OVERLAY; s_themeSel = g_themeIdx; break;
    default: break;
  }
  (void)tabOf;
}
