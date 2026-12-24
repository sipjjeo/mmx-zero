// MMX-Zero (CardputerZero native fbdev app) — port of StickS3 AI quota monitor v0.5.1
#include "app.h"
#include "net.h"
#include "gfx.h"
#include "imu.h"
#include "eco.h"
#include "camera.h"
#include "portal.h"
#include "ui.h"
#include "keys.h"
#include "font/ui_fonts.h"
#include <signal.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <thread>
#include <atomic>
#include <linux/input.h>

static volatile sig_atomic_t s_quit = 0;
static void onSig(int) { s_quit = 1; }
static std::atomic<bool> s_workerStop(false);

void uiSimShakeKey() { uiOnKey(KEY_S); }

// ---------------------------------------------------------------- demo data (only with --demo / screenshot mode)
static void fillDemo() {
  g_demo = true;
  g_cfg.accounts.clear();
  long long now = nowSec();
  auto add = [&](const char* prov, const char* label, const char* region) {
    AccountCfg a; a.provider = prov; a.label = label; a.key = "sk-demo-0000000000-abcdef123456"; a.region = region; a.enabled = true; g_cfg.accounts.push_back(a);
  };
  add("minimax", "主力", "cn"); add("deepseek", "备用", "cn"); add("kimi", "长文本", "cn"); add("openrouter", "海外", "global"); add("doubao", "方舟", "cn");
  syncAccounts();
  for (auto& s : g_accSt) { s.ok = true; s.stale = false; s.fetchedAt = now; s.latencyMs = 182; memset(s.err, 0, sizeof(s.err)); }
  { auto& s = g_accSt[0]; s.kind = ACC_WINDOW; s.w5 = {1, 24.0, 100, now + 6420, 5LL * 3600 * 1000, false}; s.wk = {1, 46.0, 100, now + 273600, 7LL * 86400 * 1000, false}; snprintf(s.source, sizeof(s.source), "remains_percent"); }
  { auto& s = g_accSt[1]; s.kind = ACC_BALANCE; s.balance = 128.40; snprintf(s.currency, sizeof(s.currency), "CNY"); s.available = true; s.granted = 20; s.toppedUp = 108.40; snprintf(s.source, sizeof(s.source), "balance"); s.ntrend = 10; for (int i = 0; i < 10; i++) s.trend[i] = 140 - i * 1.3f; }
  { auto& s = g_accSt[2]; s.kind = ACC_BALANCE; s.balance = 46.20; snprintf(s.currency, sizeof(s.currency), "CNY"); s.available = true; s.granted = 0; s.toppedUp = 46.20; snprintf(s.source, sizeof(s.source), "balance"); }
  { auto& s = g_accSt[3]; s.kind = ACC_BALANCE; s.balance = 12.35; snprintf(s.currency, sizeof(s.currency), "USD"); s.available = true; s.granted = -1; s.toppedUp = 20; snprintf(s.source, sizeof(s.source), "credits"); }
  { auto& s = g_accSt[4]; s.kind = ACC_UNSUPPORTED; snprintf(s.note, sizeof(s.note), "key 已保存 · 无公开查询接口"); }
  g_cfg.stocks = {"sh600519", "sz300750", "hk00700", "usAAPL"};
  syncStocks();
  struct SD { const char* name; float price, prev, pct, chg, open, high, low, turn; double amt; const char* vol; };
  SD sd[4] = {
    {"贵州茅台", 1523.40, 1489.20, 2.30, 34.20, 1492.00, 1528.80, 1488.10, 0.42, 56.32, "3.72万手"},
    {"宁德时代", 248.60, 251.30, -1.07, -2.70, 251.00, 252.40, 247.10, 0.88, 38.15, "15.3万手"},
    {"腾讯控股", 412.80, 408.40, 1.08, 4.40, 409.00, 414.20, 407.60, 0.31, 92.40, "22.4万股"},
    {"AAPL", 234.15, 231.90, 0.97, 2.25, 232.10, 235.00, 231.50, 0.54, 84.20, "3.6亿股"},
  };
  for (int i = 0; i < 4 && i < (int)g_stk.size(); i++) {
    auto& q = g_stk[i];
    q.ok = true; q.stale = false; q.fetchedAt = now;
    snprintf(q.name, sizeof(q.name), "%s", sd[i].name);
    q.price = sd[i].price; q.prev = sd[i].prev; q.pct = sd[i].pct; q.chg = sd[i].chg; q.open = sd[i].open; q.high = sd[i].high; q.low = sd[i].low;
    q.turnover = sd[i].turn; q.amountYi = sd[i].amt; snprintf(q.vol, sizeof(q.vol), "%s", sd[i].vol);
    q.npts = STOCK_PTS;
    for (int k = 0; k < STOCK_PTS; k++) {
      float t = (float)k / (STOCK_PTS - 1);
      q.pts[k] = q.prev + (q.price - q.prev) * t + sinf(t * 9.0f + i) * q.prev * 0.004f;
    }
  }
}

// ---------------------------------------------------------------- screenshot / keytest modes
static void saveShot(const char* dir, const char* name) {
  char path[512]; snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
  gfxSavePpm(path);
  fprintf(stderr, "shot: %s\n", path);
}

static void runShots(const char* dir, bool keytest) {
  double t = (double)nowMs() / 1000.0;
  struct Pose { float r, p, h; };
  Pose pose = {10.5f, 6.2f, 128.0f};
  imuSimSetPose(pose.r, pose.p, pose.h);
  imuPoll(t); imuPoll(t + 0.05); imuPoll(t + 0.10);
  auto snap = [&](int scr, int sub, int sel, const char* name, int ecoSt = -1) {
    if (ecoSt >= 0) ecoForceState(ecoSt);
    uiSetState(scr, sub, sel);
    double tt = (double)nowMs() / 1000.0;
    imuPoll(tt);
    uiDraw(tt + 0.03);
    saveShot(dir, name);
  };
  if (!keytest) {
    snap(0, 0, 0, "01_home");                    // SCR_HOME=0
    snap(1, 0, 0, "02_accounts");                // SCR_ACCOUNTS=1
    snap(2, 0, 0, "03_account_window");          // SCR_ACCOUNT, MiniMax
    snap(2, 0, 1, "04_account_balance");         // DeepSeek
    snap(3, 0, 0, "05_stocks");                  // SCR_STOCKS=3
    snap(4, 0, 0, "06_stock_minimax");           // SCR_STOCK=4
    snap(5, 0, 0, "07_imu_live");                // SCR_IMU=5 sub 0
    snap(5, 1, 0, "08_imu_compass");
    snap(5, 2, 0, "09_imu_hud");
    snap(5, 3, 0, "10_imu_attitude");
    snap(5, 4, 0, "11_imu_calib");
    snap(5, 5, 0, "12_imu_gesture");
    snap(6, 0, 0, "13_eco", ECO_ACTIVE);         // SCR_ECO=6
    snap(7, 0, 0, "14_system", ECO_ACTIVE);      // SCR_SYS=7
    snap(8, 0, 0, "15_portal", ECO_ACTIVE);      // SCR_PORTAL=8
    snap(9, 0, 0, "16_themes", ECO_ACTIVE);      // SCR_THEME_OVERLAY=9
    // extra states: themes & eco states & no-mag HUD
    snap(1, 0, 0, "17_theme_ocean");
    return;
  }
  // keytest: feed keys through the real input handler and snapshot transitions
  uiSetState(0, 0, 0);
  auto shotAfter = [&](const char* name) {
    double tt = (double)nowMs() / 1000.0; imuPoll(tt); uiDraw(tt + 0.03); saveShot(dir, name);
  };
  auto press = [&](int code) { uiOnKey(code); };
  shotAfter("k00_start");
  press(KEY_TAB); shotAfter("k01_tab_accounts");
  press(KEY_ENTER); shotAfter("k02_enter_account");
  press(KEY_RIGHT); shotAfter("k03_account_next");
  press(KEY_ESC); shotAfter("k04_esc_accounts");
  press(KEY_TAB); shotAfter("k05_tab_stocks");
  press(KEY_ENTER); shotAfter("k06_stock_detail");
  press(KEY_ESC); press(KEY_TAB); shotAfter("k07_tab_imu_live");
  press(KEY_RIGHT); shotAfter("k08_compass");
  press(KEY_RIGHT); shotAfter("k09_hud");
  press(KEY_RIGHT); shotAfter("k10_attitude");
  press(KEY_RIGHT); shotAfter("k11_calib");
  press(KEY_ENTER); shotAfter("k12_calib_running");
  press(KEY_ESC); press(KEY_RIGHT); shotAfter("k13_gesture");
  press(KEY_ENTER); shotAfter("k14_gesture_toggled");
  press(KEY_ESC); shotAfter("k15_imu_live_after_esc");
  press(KEY_TAB); shotAfter("k16_eco");
  press(KEY_Z); shotAfter("k17_eco_demo_eco");
  press(KEY_TAB); shotAfter("k18_sys");
  press(KEY_T); shotAfter("k19_theme_T");
  press(KEY_Y); shotAfter("k20_theme_overlay");
  press(KEY_RIGHT); press(KEY_ENTER); shotAfter("k21_theme_applied");
  press(KEY_W); shotAfter("k22_portal");
  press(KEY_ESC); shotAfter("k23_back_home");
  press(KEY_1); shotAfter("k24_theme1");
}

int main(int argc, char** argv) {
  const char* fbdev = NULL; const char* shotDir = NULL; const char* camDev = NULL; const char* keyDev = NULL;
  bool sim = false, noMag = false, demo = false, dryEco = false, noEco = false, noPortal = false, keytest = false;
  int themeArg = -1, portalPortArg = 8080; const char* camTestFile = NULL; const char* arShotFile = NULL; bool imuTest = false;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--fb") && i + 1 < argc) fbdev = argv[++i];
    else if (!strcmp(argv[i], "--shots") && i + 1 < argc) shotDir = argv[++i];
    else if (!strcmp(argv[i], "--keytest") && i + 1 < argc) { shotDir = argv[++i]; keytest = true; }
    else if (!strcmp(argv[i], "--sim")) sim = true;
    else if (!strcmp(argv[i], "--no-mag")) noMag = true;
    else if (!strcmp(argv[i], "--demo")) demo = true;
    else if (!strcmp(argv[i], "--dry-eco")) dryEco = true;
    else if (!strcmp(argv[i], "--no-eco")) noEco = true;
    else if (!strcmp(argv[i], "--no-portal")) noPortal = true;
    else if (!strcmp(argv[i], "--cam") && i + 1 < argc) camDev = argv[++i];
    else if (!strcmp(argv[i], "--key") && i + 1 < argc) keyDev = argv[++i];
    else if (!strcmp(argv[i], "--theme") && i + 1 < argc) themeArg = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--portal-port") && i + 1 < argc) portalPortArg = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--camtest") && i + 1 < argc) camTestFile = argv[++i];
    else if (!strcmp(argv[i], "--arshot") && i + 1 < argc) arShotFile = argv[++i];
    else if (!strcmp(argv[i], "--imutest")) imuTest = true;
  }
  bool headless = (fbdev && !strcmp(fbdev, "none"));
  if (shotDir || headless) dryEco = true;
  loadConfig();
  if (themeArg >= 1 && themeArg <= 6) g_cfg.theme = themeArg;
  g_themeIdx = (g_cfg.theme - 1) % 6;
  if (!noEco) g_ecoEnabled = g_cfg.eco;
  const char* poseEnv = getenv("MMX_SIM_POSE");
  if (imuTest) {
    // hardware self-test: 3 s of live IIO sampling, prints the fused snapshot and exits
    imuInit(false, noMag);
    double tEnd = (double)nowMs() / 1000.0 + 3.0;
    while ((double)nowMs() / 1000.0 < tEnd) { imuPoll((double)nowMs() / 1000.0); usleep(20000); }
    fprintf(stderr, "imutest: ver=%s hasImu=%d hasMag=%d sim=%d mount=%s(%d)\n", MMX_VERSION, (int)g_imu.hasImu, (int)g_imu.hasMag, (int)g_imu.sim, imuMountLabel(g_imu.mount), g_imu.mount);
    fprintf(stderr, "imutest: acc=(%+.3f,%+.3f,%+.3f)g gyr=(%+.2f,%+.2f,%+.2f)dps mag=(%+.1f,%+.1f,%+.1f)uT |a|=%.3f |B|=%.1f temp=%.2fC\n",
            g_imu.ax, g_imu.ay, g_imu.az, g_imu.gx, g_imu.gy, g_imu.gz, g_imu.mx, g_imu.my, g_imu.mz, g_imu.gforce, g_imu.magField, g_imu.temp);
    fprintf(stderr, "imutest: roll=%+.1f pitch=%+.1f yaw=%.1f heading=%.1f steps=%d rates=%.0f/%.0f/%.0fHz magValid=%d magAnomaly=%d\n",
            g_imu.roll, g_imu.pitch, g_imu.yaw, g_imu.heading, g_imu.steps, g_imu.accRateHz, g_imu.gyrRateHz, g_imu.magRateHz, (int)g_imu.magValid, (int)g_imu.magAnomaly);
    return 0;
  }
  if (!gfxOpen(fbdev)) { fprintf(stderr, "无法打开帧缓冲\n"); return 1; }
  imuInit(sim || headless, noMag);
  if (poseEnv) { float r = 0, p = 0, h = 0; if (sscanf(poseEnv, "%f,%f,%f", &r, &p, &h) == 3) imuSimSetPose(r, p, h); }
  ecoInit(dryEco || noEco);
  if (noEco) ecoSetEnabled(false);
  if (!noPortal) portalInit(portalPortArg); else portalInit(-1);
  camInit(camDev);
  if (camTestFile) {
    // hardware self-test: start rpicam-vid (IMX219), wait for the first 320x240 YUV420 frame, dump cropped PPM, exit
    if (!camAvailable()) { fprintf(stderr, "camtest: /usr/bin/rpicam-vid missing\n"); return 2; }
    camToggle();
    double t0 = (double)nowMs() / 1000.0; bool got = false;
    while ((double)nowMs() / 1000.0 - t0 < 12.0) { camPoll(true); if (camHasFrame()) { got = true; break; } usleep(30000); }
    if (!got) { fprintf(stderr, "camtest: no frame within 12s\n"); camToggle(); return 3; }
    camDrawDimmed(0);
    gfxSavePpm(camTestFile);
    fprintf(stderr, "camtest: OK (%.1fs) -> %s\n", (double)nowMs() / 1000.0 - t0, camTestFile);
    camToggle();
    gfxClose();
    return 0;
  }
  if (arShotFile) {
    // AR self-test: live IMX219 frame + full HUD, saved as a PPM for visual regression
    if (!camAvailable()) { fprintf(stderr, "arshot: /usr/bin/rpicam-vid missing\n"); return 2; }
    if (!camEnabled()) camToggle();
    double t0 = (double)nowMs() / 1000.0; bool got = false;
    while ((double)nowMs() / 1000.0 - t0 < 14.0) {
      camPoll(true);
      if (camHasFrame()) { if ((double)nowMs() / 1000.0 - t0 > 2.0) { got = true; break; } }
      usleep(30000);
    }
    if (!got) { fprintf(stderr, "arshot: no frame within 14s\n"); camToggle(); return 3; }
    // sustained-throughput probe: 3 s of continuous conversion, so fps reflects the real AR rate
    { double p0 = (double)nowMs() / 1000.0; int n0 = 0; double t1 = p0;
      while ((double)nowMs() / 1000.0 - p0 < 3.0) { camPoll(true); usleep(4000); }
      (void)n0; (void)t1;
      fprintf(stderr, "arshot: sustained fps=%.1f\n", camFps()); }
    imuPoll((double)nowMs() / 1000.0);
    uiSetState(5, 2, 0);
    uiDraw((double)nowMs() / 1000.0 + 0.03);
    gfxSavePpm(arShotFile);
    fprintf(stderr, "arshot: OK fps=%.1f -> %s\n", camFps(), arShotFile);
    camToggle();
    gfxClose();
    return 0;
  }
  fprintf(stderr, "mmxzero %s ready (key=%s, portal=%s)\n", MMX_VERSION, "auto", noPortal ? "off" : portalUrl().c_str());

  if (shotDir) {
    fillDemo();
    runShots(shotDir, keytest);
    gfxClose();
    return 0;
  }

  if (demo) fillDemo();
  keysOpen(keyDev);
  signal(SIGINT, onSig); signal(SIGTERM, onSig); signal(SIGHUP, onSig);
  uiInit();
  g_fetchReq = !demo;

  std::thread worker([&]() {
    while (!s_workerStop.load()) {
      if (g_fetchReq) {
        g_fetchReq = false;
        if (!demo) { accountsFetchAll(); stocksFetchAll(); }
        // Decide whether the next automatic poll should come sooner (e.g. WiFi just came up,
        // cloud temporarily unreachable) - 15 s retry instead of waiting a full pollSec.
        bool fail = false;
        for (size_t i = 0; i < g_accSt.size() && i < g_cfg.accounts.size(); i++) {
          if (g_cfg.accounts[i].enabled && !g_cfg.accounts[i].key.empty() && g_accSt[i].kind != ACC_UNSUPPORTED && !g_accSt[i].ok) fail = true;
        }
        for (auto& q : g_stk) if (!q.ok) fail = true;
        if (!demo && !wifiUp()) fail = true;
        g_fetchFailing = fail;
        g_lastFetchDoneMs = nowMs();
        usleep(100000);
      } else usleep(80000);
    }
  });

  long long escDownMs = -1;
  double lastUser = (double)nowMs() / 1000.0;
  double lastPoll = lastUser, lastDraw = 0;
  // Auto refresh scheduler: first round right away, then pollSec; 15 s retry after a failed round
  // or when WiFi (re)connects. CardputerZero owns the WiFi link, so data flows as soon as it's up.
  double nextFetchAt = 0;
  long long lastFetchDone = -1;
  while (!s_quit && !uiWantsExit()) {
    KeyEv ev;
    while (keysRead(ev)) {
      double t = (double)nowMs() / 1000.0;
      lastUser = t;
      if (g_ecoBlank || (g_ecoState != ECO_ACTIVE && (ev.value == 1 || ev.value == 0))) {
        if (ev.value == 1) { ecoWake(); continue; }
        continue;
      }
      if (ev.code == KEY_ESC) {
        if (ev.value == 1) escDownMs = ev.tMs;
        else if (ev.value == 0 && escDownMs >= 0) {
          long long held = ev.tMs - escDownMs; escDownMs = -1;
          if (held >= 700) { s_quit = 1; } else uiOnEsc();
        }
        continue;
      }
      if (ev.value != 1) continue;
      uiOnKey(ev.code);
    }
    portalPoll();
    double now = (double)nowMs() / 1000.0;
    wifiRefresh(now);
    if (g_lastFetchDoneMs != lastFetchDone) {
      lastFetchDone = g_lastFetchDoneMs;
      nextFetchAt = (double)lastFetchDone / 1000.0 + (g_fetchFailing ? 15.0 : (double)g_cfg.pollSec);
    }
    if (!g_fetchReq && now >= nextFetchAt) { g_fetchReq = true; nextFetchAt = now + (double)g_cfg.pollSec; }
    if (now - lastPoll >= 0.02) { imuPoll(now); lastPoll = now; }
    if (imuTakeShake()) uiOnShake();   // gated: enabled + home screen only
    uiMaintain();         // HUD page auto-starts the IMX219 stream on entry
    bool hudOn = uiIsHud() && !g_ecoBlank;
    camPoll(uiIsHud());   // IMX219 rpicam-vid runs only while the HUD page is visible
    // User activity = key touched within 0.5 s, device being moved/rotated, or the HUD/AR page is open.
    // While the screen is already blanked only a key press wakes it (motion cannot wake from DOZE/HIB).
    bool moving = g_imu.hasImu && !g_imu.sim && !g_ecoBlank &&
                  (fabsf(g_imu.gforce - 1.0f) > 0.12f || (g_imu.gx * g_imu.gx + g_imu.gy * g_imu.gy + g_imu.gz * g_imu.gz) > 225.0f);
    bool activeNow = ((now - lastUser) < 0.5) || (!g_ecoBlank && (hudOn || camEnabled() || moving));
    ecoPoll(now, activeNow);
    bool arLive = uiIsHud() && !g_ecoBlank;
    if (now - lastDraw >= (arLive ? 0.032 : 0.05)) {   // AR/HUD runs at ~30 fps, menus stay at 20
      lastDraw = now;
      if (!g_ecoBlank) { uiDraw(now); gfxPresent(); }
    }
    usleep(4000);
  }
  s_workerStop = true;
  if (worker.joinable()) worker.join();
  saveConfig();
  ecoRestore();   // never leave the backlight at 0% for the launcher after exit (old build did)
  gfxClose();
  netShutdown();
  return 0;
}