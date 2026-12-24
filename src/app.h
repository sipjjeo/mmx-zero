// MMX-Zero for CardputerZero — data model & globals
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include <mutex>

#define SCR_W 320
#define SCR_H 170
#define MAX_ACCOUNTS 8
#define MAX_STOCKS 8
#define STOCK_PTS 48
#define MMX_VERSION "1.3.0"

enum AccKind { ACC_UNKNOWN = 0, ACC_WINDOW = 1, ACC_BALANCE = 2, ACC_UNSUPPORTED = 3 };

struct WindowState {
  int status = -1;             // 0 active / 1 exhausted / other unknown (-1 n/a)
  double usedPct = -1;         // percent 0..100, <0 unknown
  double limitPct = 100;       // total (usually 100)
  long long resetAt = 0;       // unix seconds
  long long windowMs = 0;      // window length
  bool unknown = true;
};

struct AccountCfg {
  std::string provider;        // minimax / deepseek / kimi / siliconflow / openrouter / doubao
  std::string label;
  std::string key;
  std::string region;          // cn / global
  bool enabled = true;
};

struct AccState {
  bool ok = false;
  bool stale = true;
  long long fetchedAt = 0;
  uint32_t latencyMs = 0;
  uint8_t kind = ACC_UNKNOWN;
  char err[96] = {0};
  WindowState w5;
  WindowState wk;
  double balance = 0;
  char currency[8] = {0};
  bool available = true;
  double granted = -1;
  double toppedUp = -1;
  char source[24] = {0};       // endpoint family in use (token_plan / balance ...)
  char note[24] = {0};
  // tiny in-memory balance trend (kept across refreshes)
  float trend[24];
  int ntrend = 0;
};

struct StockQuote {
  bool ok = false;
  bool stale = true;
  long long fetchedAt = 0;
  char sym[12] = {0};
  char code[12] = {0};
  char name[40] = {0};
  char mkt[4] = {0};
  char cur[8] = {0};
  uint8_t dec = 2;
  float price = 0, prev = 0, open = 0, high = 0, low = 0, pct = 0, chg = 0, turnover = 0;
  double amountYi = 0;
  char vol[20] = {0};
  uint8_t npts = 0;
  float pts[STOCK_PTS] = {0};
};

struct Config {
  std::string ssid, pass;      // reserved (not used by native Wi-Fi stack)
  int pollSec = 60;
  int theme = 1;               // 1..6
  bool imu = true;
  bool shakeEnabled = true;    // 摇一摇切主题（需加速度+陀螺双确认，仅首页生效）
  bool eco = true;
  bool beep = true;
  bool stockBeep = true;
  float stockAlertPct = 3.0f;
  float declination = -6.2f;   // 广州磁偏角（东偏为正）
  float shakeThresh = 1.9f;
  int hudColor = 0;            // 0 amber, 1 green
  int imuMount = 1;            // 固定为硬件贴装方向 -90°（CardputerZero BMI270 焊死，不可配置）
  int ecoIdleSec = 240;        // 空闲多少秒后自动熄屏（15..3600，默认 240）
  bool camRot180 = true;       // IMX219 输出上下颠倒，默认旋转 180° 校正
  bool camMirrorH = false;     // AR 画面额外水平镜像（可选）
  int camFov = 1;              // AR 视野: 0=标准(等比) 1=广角(全画幅) 2=自然(轻度压缩)
  int camGrade = 0;            // AR 画面调色: 0=自然彩色 1=琥珀单色 2=夜视绿
  int brightness = 80;         // 背光亮度基准百分比 (backlight max=100)
  std::vector<AccountCfg> accounts;
  std::vector<std::string> stocks;
};

extern Config g_cfg;
extern std::vector<AccState> g_accSt;
extern std::vector<StockQuote> g_stk;
extern std::mutex g_dataMu;
extern bool g_demo;
extern long long g_bootMs;
long long nowMs();
long long nowSec();
std::string mmxHome();
void syncAccounts();
void syncStocks();
bool loadConfig();
void saveConfig();

// providers
void accountsFetchAll(bool force = true);
void stocksFetchAll();
bool stockFetchMinute(int idx);
std::string maskKey(const std::string& k);
bool providerIsUnsupported(const std::string& p);