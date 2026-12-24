// ECO-Zero power management for CardputerZero — strictly based on what the CM0/RP3A0 + Debian 13
// user session actually allows (no pretending):
//   writable  : /sys/class/backlight/backlight/brightness (0..100, group video)
//   read-only : soc thermal_zone0, power_supply/bq27220-0, rtc0 (RX8130CE), /sys/power/state (empty)
//   NOT usable by user daxiong: fb0/blank, cpufreq scaling_governor/max_freq, RTC wakealarm (absent),
//                               suspend-to-RAM (kernel exposes nothing), iw (not installed; NetworkManager nmcli only)
#pragma once
#include <stdint.h>
#include <string>

enum EcoState { ECO_ACTIVE = 0, ECO_ECO = 1, ECO_DOZE = 2, ECO_HIB = 3, ECO_SUSP = 4 };

struct EcoProbeInfo {
  // display backlight (M5IOE1 PYG10_BL_PWM, max_brightness=100)
  bool hasBl = false, blWritable = false;
  int blMax = 100, blCur = 0;
  // diagnostics / capability flags shown in UI (true only when actually usable)
  bool hasFbBlank = false, fbBlankWritable = false;
  bool hasGov = false, govWritable = false; std::string gov;
  bool hasWake = false;             // RX8130CE wakealarm (kernel driver exposes none)
  bool hasPowerState = false;       // /sys/power/state non-empty (no mem/disk on this kernel)
  std::string powerState;
  bool canDim = false, canSuspend = false;
  // BQ27220 fuel gauge + SoC thermal + RTC + board id
  bool hasBat = false; int batPct = -1; std::string batStatus;
  float batVoltV = 0, batCurMa = 0;
  bool hasThermal = false; float cpuTempC = 0;
  std::string rtcName, hwId;
};

extern int g_ecoState;          // EcoState
extern bool g_ecoEnabled;
extern bool g_ecoBlank;         // backlight off / redraw paused (DOZE / HIBERNATE)
extern EcoProbeInfo g_ecoProbe;

void ecoInit(bool dryRun);
void ecoPoll(double nowSecF, bool userActive);
void ecoSetEnabled(bool en);
void ecoWake();                 // any key: wake from doze/hibernate
void ecoNoteActivity();         // reset the idle timer (portal action / external activity)
int ecoDemoCycle();             // Z key: cycle demo state
void ecoForceState(int st);
void ecoRestore();              // app exit / signal: restore backlight to g_cfg.brightness
bool ecoWakeAlarmSupported();
const char* ecoStateName(int st);
std::string ecoProbeSummary();
// re-apply backlight for current ECO state after g_cfg.brightness changed from the web portal
void ecoApplyBrightness();
