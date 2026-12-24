#include "eco.h"
#include "app.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

int g_ecoState = ECO_ACTIVE;
bool g_ecoEnabled = true;
bool g_ecoBlank = false;
EcoProbeInfo g_ecoProbe;
static bool s_dryRun = false;
static double s_lastChange = 0, s_lastUser = 0, s_lastBatRead = 0;
static int s_forced = -1;
static int s_appliedBright = -1;

static std::string readStr(const std::string& path, const char* def = "") {
  FILE* f = fopen(path.c_str(), "r"); if (!f) return def;
  char b[128] = {0}; if (!fgets(b, sizeof(b), f)) { fclose(f); return def; }
  fclose(f);
  std::string s = b; while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  return s;
}
static bool writeStr(const std::string& path, const std::string& s) {
  if (s_dryRun) return false;
  FILE* f = fopen(path.c_str(), "w"); if (!f) return false;
  bool ok = fwrite(s.c_str(), 1, s.size(), f) == s.size(); fclose(f); return ok;
}
static bool rdInt(const std::string& path, int& v) {
  std::string s = readStr(path); if (s.empty()) return false;
  v = atoi(s.c_str()); return true;
}

static void readBattery() {
  const char* dir = "/sys/class/power_supply/bq27220-0";
  int cap;
  if (!rdInt(std::string(dir) + "/capacity", cap)) return;
  g_ecoProbe.hasBat = true;
  g_ecoProbe.batPct = cap;
  g_ecoProbe.batStatus = readStr(std::string(dir) + "/status", "Unknown");
  int uv = 0, ua = 0;
  if (rdInt(std::string(dir) + "/voltage_now", uv)) g_ecoProbe.batVoltV = uv / 1000000.0f;
  if (rdInt(std::string(dir) + "/current_now", ua)) g_ecoProbe.batCurMa = ua / 1000.0f;
}
static void readThermal() {
  int t = 0;
  if (rdInt("/sys/class/thermal/thermal_zone0/temp", t)) { g_ecoProbe.hasThermal = true; g_ecoProbe.cpuTempC = t / 1000.0f; }
}

void ecoInit(bool dryRun) {
  s_dryRun = dryRun;
  int keepBrightPct = g_cfg.brightness;
  g_ecoProbe = EcoProbeInfo();
  // ---- backlight: /sys/class/backlight/backlight/brightness (0..max_brightness=100), writable by group video
  const std::string blDir = "/sys/class/backlight/backlight";
  const std::string bl = blDir + "/brightness";
  if (access(bl.c_str(), R_OK) == 0) {
    g_ecoProbe.hasBl = true;
    g_ecoProbe.blWritable = access(bl.c_str(), W_OK) == 0;
    int mx = 100, cur = 0;
    rdInt(blDir + "/max_brightness", mx); rdInt(bl, cur);
    g_ecoProbe.blMax = mx > 0 ? mx : 100;
    g_ecoProbe.blCur = cur;
    g_ecoProbe.canDim = g_ecoProbe.blWritable;
  }
  // ---- fb blank: present but root-only on stock udev -> report, never write
  const std::string fbl = "/sys/class/graphics/fb0/blank";
  if (access(fbl.c_str(), F_OK) == 0) {
    g_ecoProbe.hasFbBlank = true;
    g_ecoProbe.fbBlankWritable = access(fbl.c_str(), W_OK) == 0;
  }
  // ---- cpufreq: ondemand / 600000..1000000 kHz, root-only on stock udev -> report, never write
  const std::string govPath = "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor";
  if (access(govPath.c_str(), R_OK) == 0) {
    g_ecoProbe.hasGov = true;
    g_ecoProbe.govWritable = access(govPath.c_str(), W_OK) == 0;
    g_ecoProbe.gov = readStr(govPath);
  }
  // ---- RTC RX8130CE on i2c-1 0x32 (rtc0, driver rtc-ds1307): no wakealarm attribute exposed by this kernel
  g_ecoProbe.rtcName = readStr("/sys/class/rtc/rtc0/name");
  g_ecoProbe.hasWake = access("/sys/class/rtc/rtc0/wakealarm", W_OK) == 0;
  // ---- /sys/power/state is empty on CM0 (only pm_freeze_timeout); no mem_sleep -> no suspend-to-RAM
  std::string ps = readStr("/sys/power/state");
  if (!ps.empty()) { g_ecoProbe.hasPowerState = true; g_ecoProbe.powerState = ps; }
  g_ecoProbe.canSuspend = g_ecoProbe.hasPowerState && ps.find("mem") != std::string::npos && access("/sys/power/state", W_OK) == 0;
  // ---- board id (m5ioe1 driver) + battery + SoC thermal
  g_ecoProbe.hwId = readStr("/proc/cardputerzero_hw_id");
  readBattery();
  readThermal();

  g_ecoEnabled = true;
  g_ecoState = ECO_ACTIVE;
  s_forced = -1;
  s_appliedBright = -1;
  // ACTIVE baseline: restore backlight (a previous build / crashed run may have left brightness at 0)
  if (!dryRun && g_ecoProbe.blWritable) writeStr(bl, std::to_string(g_ecoProbe.blMax * keepBrightPct / 100));
  g_ecoProbe.blCur = g_ecoProbe.blWritable ? g_ecoProbe.blMax * keepBrightPct / 100 : g_ecoProbe.blCur;
  s_appliedBright = keepBrightPct;
  fprintf(stderr, "eco: bl=%d(w=%d,%d/%d) fbb=%d(w=%d) gov=%d(%s,w=%d) wake=%d pstate=%d(%s) bat=%d(%d%% %.2fV %.0fmA) temp=%.1f hw=%s rtc=%s\n",
          g_ecoProbe.hasBl, g_ecoProbe.blWritable, g_ecoProbe.blCur, g_ecoProbe.blMax,
          g_ecoProbe.hasFbBlank, g_ecoProbe.fbBlankWritable, g_ecoProbe.hasGov, g_ecoProbe.gov.c_str(), g_ecoProbe.govWritable,
          g_ecoProbe.hasWake, g_ecoProbe.hasPowerState, g_ecoProbe.powerState.c_str(),
          g_ecoProbe.hasBat, g_ecoProbe.batPct, g_ecoProbe.batVoltV, g_ecoProbe.batCurMa, g_ecoProbe.cpuTempC,
          g_ecoProbe.hwId.c_str(), g_ecoProbe.rtcName.c_str());
}

const char* ecoStateName(int st) {
  switch (st) { case ECO_ACTIVE: return "ACTIVE"; case ECO_ECO: return "ECO"; case ECO_DOZE: return "DOZE"; case ECO_HIB: return "HIBERNATE"; case ECO_SUSP: return "SUSPEND"; }
  return "?";
}
bool ecoWakeAlarmSupported() { return g_ecoProbe.hasWake && g_ecoProbe.canSuspend; }
std::string ecoProbeSummary() {
  // what is really usable on this board: backlight dim/off only (fb blank + cpufreq + suspend need root/kernel support)
  char b[160];
  snprintf(b, sizeof(b), "背光%s 调频%s 挂起%s 闹钟%s",
           g_ecoProbe.canDim ? "✓" : "✗", g_ecoProbe.govWritable ? "✓" : "✗",
           g_ecoProbe.canSuspend ? "✓" : "✗", g_ecoProbe.hasWake ? "✓" : "✗");
  return b;
}

static void setBrightnessPct(int pct) {
  if (!g_ecoProbe.hasBl || !g_ecoProbe.canDim) return;
  if (pct < 0) pct = 0; if (pct > 100) pct = 100;
  if (s_dryRun) { s_appliedBright = pct; g_ecoProbe.blCur = g_ecoProbe.blMax * pct / 100; return; }
  if (s_appliedBright == pct) return;
  int v = g_ecoProbe.blMax * pct / 100;
  if (writeStr("/sys/class/backlight/backlight/brightness", std::to_string(v))) {
    g_ecoProbe.blCur = v; s_appliedBright = pct;
  } else {
    // lost write permission mid-run: stop trying so we don't spam
    g_ecoProbe.canDim = false;
  }
}

static void applyState(int st) {
  switch (st) {
    case ECO_ACTIVE:
      setBrightnessPct(g_cfg.brightness);
      g_ecoBlank = false;
      break;
    case ECO_ECO:
      setBrightnessPct(g_cfg.brightness * 45 / 100);   // 80% -> 36%
      g_ecoBlank = false;
      break;
    case ECO_DOZE:
    case ECO_HIB:
      setBrightnessPct(0);                             // backlight off (the only panel power control daxiong can write)
      g_ecoBlank = true;                               // main loop pauses uiDraw/gfxPresent while blanked
      break;
    case ECO_SUSP:
      // CM0 kernel has no suspend-to-RAM (/sys/power/state empty) and RX8130CE exposes no wakealarm:
      // keep the screen as-is, only report the state (never pretend to suspend).
      fprintf(stderr, "eco: SUSPEND unavailable on CardputerZero (no /sys/power/state mem, no rtc wakealarm)\n");
      break;
  }
  g_ecoState = st;
}

void ecoRestore() {
  if (g_ecoProbe.hasBl && g_ecoProbe.canDim) {
    s_appliedBright = -1;
    setBrightnessPct(g_cfg.brightness);
  }
  g_ecoBlank = false;
  g_ecoState = ECO_ACTIVE;
}

void ecoNoteActivity() {
  s_lastUser = (double)nowMs() / 1000.0;
}

void ecoWake() {
  if (g_ecoBlank || g_ecoState != ECO_ACTIVE) {
    s_forced = -1;
    s_appliedBright = -1;
    applyState(ECO_ACTIVE);
    g_ecoBlank = false;
    s_lastUser = (double)nowMs() / 1000.0;
    s_lastChange = s_lastUser;
    fprintf(stderr, "eco: wake -> ACTIVE (backlight %d%%, battery %d%%)\n", g_cfg.brightness, g_ecoProbe.batPct);
  }
}

void ecoApplyBrightness() {
  if (!g_ecoProbe.hasBl || !g_ecoProbe.canDim) return;
  s_appliedBright = -1;
  if (g_ecoState == ECO_ACTIVE) setBrightnessPct(g_cfg.brightness);
  else if (g_ecoState == ECO_ECO) setBrightnessPct(g_cfg.brightness * 45 / 100);
}

void ecoSetEnabled(bool en) {
  g_ecoEnabled = en;
  g_cfg.eco = en;
  if (!en) { s_forced = -1; applyState(ECO_ACTIVE); }
}

int ecoDemoCycle() {
  int next = (g_ecoState + 1) % 5;
  ecoForceState(next);
  return next;
}

void ecoForceState(int st) {
  if (st < 0 || st > 4) return;
  s_lastChange = (double)nowMs() / 1000.0;
  if (st == ECO_SUSP) {
    // not supported by hardware/kernel: do not touch backlight/blank state
    s_forced = -1;
    fprintf(stderr, "eco: SUSPEND unavailable on CardputerZero\n");
    applyState(ECO_ACTIVE);
    return;
  }
  s_forced = st;
  applyState(st);
}

static bool isBeijingNight(long long nowSecT) {
  time_t t = (time_t)(nowSecT + 8 * 3600);
  struct tm tmv; gmtime_r(&t, &tmv);
  int h = tmv.tm_hour, wd = tmv.tm_wday;
  bool weekday = (wd >= 1 && wd <= 5);
  if (weekday) {
    int mins = h * 60 + tmv.tm_min;
    if ((mins >= 9 * 60 + 25 && mins <= 11 * 60 + 35) || (mins >= 12 * 60 + 55 && mins <= 15 * 60 + 5)) return false;
  }
  return (h >= 23 || h < 7);
}

void ecoPoll(double nowSecF, bool userActive) {
  if (userActive) s_lastUser = nowSecF;
  // refresh gauge/thermal every 2 s (sysfs is cheap, but no need to burn cycles)
  if (nowSecF - s_lastBatRead > 2.0) { s_lastBatRead = nowSecF; readBattery(); readThermal(); }
  if (s_forced >= 0) {
    if (nowSecF - s_lastChange > 15.0) s_forced = -1;   // manual demo holds 15 s then auto resumes
    else return;
  }
  if (!g_ecoEnabled) {
    if (g_ecoState != ECO_ACTIVE) applyState(ECO_ACTIVE);
    return;
  }
  if (s_dryRun) return;
  if (nowSecF - s_lastChange < 2.5) return;             // 2.5 s debounce
  int idleSec = g_cfg.ecoIdleSec; if (idleSec < 15) idleSec = 15; if (idleSec > 3600) idleSec = 3600;
  bool idle = (nowSecF - s_lastUser) > (double)idleSec;
  int target;
  if (!idle) target = ECO_ACTIVE;
  else {
    bool charging = g_ecoProbe.batStatus.find("Charging") != std::string::npos || g_ecoProbe.batStatus == "Full";
    if (charging) target = ECO_ACTIVE;
    else if (isBeijingNight(nowSec())) target = ECO_HIB;
    else target = ECO_DOZE;
  }
  if (target != g_ecoState) {
    applyState(target);
    s_lastChange = nowSecF;
    fprintf(stderr, "eco: auto -> %s (backlight %d%%)\n", ecoStateName(target), (g_ecoState == ECO_ACTIVE) ? g_cfg.brightness : (g_ecoState == ECO_ECO ? g_cfg.brightness * 45 / 100 : 0));
  }
}
