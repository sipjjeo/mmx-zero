#include "imu.h"
#include "app.h"
#include "third_party/cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dirent.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>

ImuView g_imu;
static bool s_sim = false, s_noMag = false;
static std::string s_accDev, s_gyrDev, s_magDev; // dirs under /sys/bus/iio/devices/iio:deviceN
static float s_accScale[3] = {0, 0, 0}, s_gyrScale[3] = {0, 0, 0}, s_magScale[3] = {0, 0, 0};
static bool s_haveAccScale = false, s_haveGyrScale = false, s_haveMagScale = false;
static bool s_shakeEvt = false;
static double s_lastShake = 0;
static double s_shakeArmAt = 0;        // settle window after init (monotonic seconds)
static int s_shakeHits = 0;            // samples above threshold inside one window
static double s_shakeWinStart = 0;
static float s_agLp[3] = {0, 0, 0};    // low-passed accelerometer (gravity) for high-pass
static bool s_lpInit = false;
static float q0, q1, q2, q3;
static float ix, iy, iz;
static bool s_fused;
static float s_lastPoll;
static std::string s_stepsPath;     // bmi270 in_steps_input (hardware pedometer)
static double s_lastStepsRead = 0;
static float s_accRate = 0, s_gyrRate = 0, s_magRate = 0;

// CardputerZero 上 BMI270 的贴装方向相对屏幕是旋转 90° 的（传感器 +X 指向屏幕下方/键盘，
// +Y 指向屏幕右侧，+Z 垂直屏幕指向用户）。实测：立在支架上静置时 accel 只有 -X 为 -1g，
// 后仰时 -X≈0.8g、+Z≈0.6g。旋转必须是 proper rotation（det=+1），手性不能翻转。
// mount: 0=0°, 1=-90°(默认), 2=180°, 3=+90°，均为绕屏幕法线(Z)旋转。
static inline void applyMount(int m, float& x, float& y, float& z) {
  switch (m & 3) {
    case 1: { float nx = y, ny = -x; x = nx; y = ny; break; }        // -90°: body X=+sensorY, Y=-sensorX
    case 2: { x = -x; y = -y; break; }                                // 180°
    case 3: { float nx = -y, ny = x; x = nx; y = ny; break; }        // +90°
    default: break;
  }
}
const char* imuMountLabel(int mount) {
  switch (mount & 3) { case 0: return "0°"; case 1: return "-90°"; case 2: return "180°"; default: return "+90°"; }
}
static void mahonyInit();
static bool rdText(const std::string& path, std::string& out) {
  FILE* f = fopen(path.c_str(), "r"); if (!f) return false;
  char b[128] = {0}; bool ok = fgets(b, sizeof(b), f) != NULL; fclose(f);
  if (!ok) return false;
  out = b; while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
  return true;
}
void imuResetFusion() {
  q0 = 1; q1 = q2 = q3 = 0; ix = iy = iz = 0; s_fused = false; s_lpInit = false;
  s_shakeHits = 0; s_shakeWinStart = 0; s_agLp[0] = s_agLp[1] = s_agLp[2] = 0; s_shakeArmAt = 0;
}

// calibration
static bool s_calSaved = false;
static float s_gyrBias[3] = {0, 0, 0};
static float s_accOff[3] = {0, 0, 0};
static float s_magOff[3] = {0, 0, 0};
static float s_magScaleFix[3] = {1, 1, 1};

static bool rdFloat(const std::string& path, float& out) {
  FILE* f = fopen(path.c_str(), "r"); if (!f) return false;
  char b[64]; bool ok = fgets(b, sizeof(b), f) != NULL; fclose(f);
  if (!ok) return false;
  char* e = NULL; double d = strtod(b, &e);
  if (e == b) return false;
  out = (float)d; return true;
}
static bool readVec(const std::string& dev, const char* prefix, float* v) {
  return rdFloat(dev + "/" + prefix + "_x_raw", v[0]) && rdFloat(dev + "/" + prefix + "_y_raw", v[1]) && rdFloat(dev + "/" + prefix + "_z_raw", v[2]);
}
static void readScale(const std::string& dev, const char* prefix, float* sc, bool& have) {
  // Some IIO drivers (bmi270 here) expose only one shared <prefix>_scale, not per-axis *_x_scale.
  float sx = 0, sy = 0, sz = 0;
  if (rdFloat(dev + "/" + prefix + "_x_scale", sx) && rdFloat(dev + "/" + prefix + "_y_scale", sy) && rdFloat(dev + "/" + prefix + "_z_scale", sz) && sx > 0 && sy > 0 && sz > 0) {
    sc[0] = sx; sc[1] = sy; sc[2] = sz; have = true; return;
  }
  float one = 0;
  if (rdFloat(dev + "/" + prefix + "_scale", one) && one > 0) {
    sc[0] = sc[1] = sc[2] = one; have = true; return;
  }
  have = false;
}

void imuInit(bool forceSim, bool noMag) {
  s_sim = forceSim; s_noMag = noMag;
  s_shakeEvt = false; s_lastShake = 0; s_shakeArmAt = 0; s_shakeHits = 0; s_shakeWinStart = 0; s_lpInit = false;
  s_accDev.clear(); s_gyrDev.clear(); s_magDev.clear();
  memset(&g_imu, 0, sizeof(g_imu));
  DIR* d = opendir("/sys/bus/iio/devices");
  if (d) {
    struct dirent* e;
    while ((e = readdir(d))) {
      if (strncmp(e->d_name, "iio:device", 10) != 0) continue;
      std::string dir = std::string("/sys/bus/iio/devices/") + e->d_name;
      std::string namePath = dir + "/name";
      FILE* f = fopen(namePath.c_str(), "r"); if (!f) continue;
      char nm[64] = {0}; if (!fgets(nm, sizeof(nm), f)) { fclose(f); continue; }
      fclose(f);
      std::string n = nm; while (!n.empty() && (n.back() == '\n' || n.back() == '\r')) n.pop_back();
      if (n.find("bmi") != std::string::npos || n.find("BMI") != std::string::npos) {
        if (access((dir + "/in_accel_x_raw").c_str(), R_OK) == 0) s_accDev = dir;
        if (access((dir + "/in_anglvel_x_raw").c_str(), R_OK) == 0) s_gyrDev = dir;
      }
      if (n.find("bmm") != std::string::npos || n.find("BMM") != std::string::npos || n.find("magn") != std::string::npos) {
        if (access((dir + "/in_magn_x_raw").c_str(), R_OK) == 0) s_magDev = dir;
      }
    }
    closedir(d);
  }
  if (!s_accDev.empty()) { readScale(s_accDev, "in_accel", s_accScale, s_haveAccScale); }
  if (!s_gyrDev.empty()) { readScale(s_gyrDev, "in_anglvel", s_gyrScale, s_haveGyrScale); }
  if (!s_magDev.empty() && !s_noMag) { readScale(s_magDev, "in_magn", s_magScale, s_haveMagScale); }
  // sampling rates actually configured by the kernel driver (bmi270: accel 100 Hz, gyro 200 Hz; bmm150: mag 10 Hz)
  s_accRate = 0; s_gyrRate = 0; s_magRate = 0;
  if (!s_accDev.empty()) rdFloat(s_accDev + "/in_accel_sampling_frequency", s_accRate);
  if (!s_gyrDev.empty()) rdFloat(s_gyrDev + "/in_anglvel_sampling_frequency", s_gyrRate);
  if (!s_magDev.empty()) rdFloat(s_magDev + "/in_magn_sampling_frequency", s_magRate);
  g_imu.accRateHz = s_accRate; g_imu.gyrRateHz = s_gyrRate; g_imu.magRateHz = s_magRate;
  // BMI270 hardware pedometer (in_steps_en=0 is root-only on stock udev; in_steps_input is still readable)
  s_stepsPath.clear(); s_lastStepsRead = 0; g_imu.steps = -1;
  if (!s_accDev.empty() && access((s_accDev + "/in_steps_input").c_str(), R_OK) == 0) s_stepsPath = s_accDev + "/in_steps_input";
  mahonyInit();
  s_shakeEvt = false; s_lastShake = 0; s_shakeArmAt = 0; s_shakeHits = 0; s_shakeWinStart = 0; s_lpInit = false;
  s_agLp[0] = s_agLp[1] = s_agLp[2] = 0;
  g_imu.mount = 1;   // fixed CardputerZero hardware mounting (-90 deg), see applyMount()
  g_imu.hasImu = !s_accDev.empty() && !s_gyrDev.empty() && !forceSim;
  g_imu.hasMag = !s_magDev.empty() && !noMag && !forceSim;
  g_imu.sim = forceSim || !g_imu.hasImu;
  g_imu.magValid = g_imu.hasMag;
  // load calibration
  std::string p = mmxHome() + "/imu_cal.json";
  FILE* f = fopen(p.c_str(), "rb");
  if (f) {
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    std::string buf(n > 0 ? n : 0, 0); if (n > 0) fread(&buf[0], 1, n, f); fclose(f);
    cJSON* r = cJSON_Parse(buf.c_str());
    if (r) {
      cJSON* g = cJSON_GetObjectItem(r, "gyroBias");
      if (g && cJSON_IsArray(g) && cJSON_GetArraySize(g) == 3) { for (int i = 0; i < 3; i++) s_gyrBias[i] = (float)cJSON_GetArrayItem(g, i)->valuedouble; s_calSaved = true; }
      cJSON* a = cJSON_GetObjectItem(r, "accOff");
      if (a && cJSON_IsArray(a) && cJSON_GetArraySize(a) == 3) for (int i = 0; i < 3; i++) s_accOff[i] = (float)cJSON_GetArrayItem(a, i)->valuedouble;
      cJSON* m = cJSON_GetObjectItem(r, "magOff");
      if (m && cJSON_IsArray(m) && cJSON_GetArraySize(m) == 3) for (int i = 0; i < 3; i++) s_magOff[i] = (float)cJSON_GetArrayItem(m, i)->valuedouble;
      cJSON* ms = cJSON_GetObjectItem(r, "magScale");
      if (ms && cJSON_IsArray(ms) && cJSON_GetArraySize(ms) == 3) for (int i = 0; i < 3; i++) s_magScaleFix[i] = (float)cJSON_GetArrayItem(ms, i)->valuedouble;
      cJSON_Delete(r);
    }
  }
  fprintf(stderr, "imu: acc=%s gyr=%s mag=%s sim=%d mount=%s rates=%.0f/%.0f/%.0fHz steps=%s\n",
          s_accDev.empty() ? "-" : s_accDev.c_str(), s_gyrDev.empty() ? "-" : s_gyrDev.c_str(), s_magDev.empty() ? "-" : s_magDev.c_str(), (int)g_imu.sim,
          imuMountLabel(1), s_accRate, s_gyrRate, s_magRate, s_stepsPath.empty() ? "n/a" : "in_steps_input");
}

// ---------------------------------------------------------------- Mahony fusion
static void mahonyInit() { q0 = 1; q1 = q2 = q3 = 0; ix = iy = iz = 0; s_fused = false; s_lastPoll = 0; }

// 6-axis (accel + gyro) Mahony attitude filter. BMM150 is NOT fed into attitude update:
// this unit's magnetometer has a large hard-iron offset (~85 uT raw vs ~50 uT earth field), so
// letting it pull the quaternion tilts roll/pitch. Yaw/heading is instead computed directly from
// the tilt-compensated magnetometer vector in imuPoll(), so gyro yaw drift never matters here.
static void mahonyUpdate(float gx, float gy, float gz, float ax, float ay, float az, float dt) {
  float norm = sqrtf(ax * ax + ay * ay + az * az);
  if (norm == 0) return;
  float nax = ax / norm, nay = ay / norm, naz = az / norm;
  float vx = 2 * (q1 * q3 - q0 * q2), vy = 2 * (q0 * q1 + q2 * q3), vz = q0 * q0 - q1 * q1 - q2 * q2 + q3 * q3;
  float ex = nay * vz - naz * vy, ey = naz * vx - nax * vz, ez = nax * vy - nay * vx;
  float Kp = 1.0f, Ki = 0.05f;
  ix += Ki * ex * dt; iy += Ki * ey * dt; iz += Ki * ez * dt;
  gx += Kp * ex + ix; gy += Kp * ey + iy; gz += Kp * ez + iz;
  float dq0 = 0.5f * (-q1 * gx - q2 * gy - q3 * gz);
  float dq1 = 0.5f * (q0 * gx + q2 * gz - q3 * gy);
  float dq2 = 0.5f * (q0 * gy - q1 * gz + q3 * gx);
  float dq3 = 0.5f * (q0 * gz + q1 * gy - q2 * gx);
  q0 += dq0 * dt; q1 += dq1 * dt; q2 += dq2 * dt; q3 += dq3 * dt;
  norm = sqrtf(q0 * q0 + q1 * q1 + q2 * q2 + q3 * q3);
  if (norm > 0) { q0 /= norm; q1 /= norm; q2 /= norm; q3 /= norm; }
}

// ---------------------------------------------------------------- simulation
static float s_simRoll = 10, s_simPitch = 6, s_simHdg = 128, s_simT = 0;
static bool s_simPoseLocked = false;
void imuSimSetPose(float roll, float pitch, float heading) { s_simRoll = roll; s_simPitch = pitch; s_simHdg = heading; s_simPoseLocked = true; }

// ---------------------------------------------------------------- shake
bool imuTakeShake() { bool v = s_shakeEvt; s_shakeEvt = false; return v; }

// geometry helpers for HUD: gravity in body frame from roll/pitch, and magnetic field vector
void imuSimGeometry(float roll, float pitch, float heading, float* ax, float* ay, float* az, float* mx, float* my, float* mz, float* gx, float* gy, float* gz) {
  // Body frame = CardputerZero screen frame: X right, Y up along the screen, Z out of the screen toward user.
  // IMX219 sits on the back (looks along -Z), so the AR camera frame is (forward,right,down)=(-Z, X, -Y).
  // Angles below are camera-frame: roll right-wing-down positive, pitch nose-up positive, heading clockwise from north.
  float r = roll / 57.29578f, p = pitch / 57.29578f, h = heading / 57.29578f;
  // At rest the accelerometer reads the reaction (up) vector expressed in the body frame.
  *ax = -sinf(r) * cosf(p);
  *ay = cosf(r) * cosf(p);
  *az = -sinf(p);
  // Magnetic field: horizontal north component C, vertical-down S (inclination ~50 deg in Guangzhou).
  float inc = 50.0f / 57.29578f, F = 50.0f, C = F * cosf(inc), S = F * sinf(inc);
  *mx = -C * sinf(h);
  *my = -S;
  *mz = -C * cosf(h);
  *gx = 0; *gy = 0; *gz = 0;
}

void imuPoll(double nowSecF) {
  float dt = s_lastPoll == 0 ? 0.05f : (float)(nowSecF - s_lastPoll);
  if (dt <= 0) dt = 0.01f; if (dt > 0.2f) dt = 0.2f;
  s_lastPoll = (float)nowSecF;
  float ax = 0, ay = 0, az = 0, gx = 0, gy = 0, gz = 0, mx = 0, my = 0, mz = 0, temp = 0;
  if (g_imu.sim) {
    s_simT += dt;
    float roll = s_simRoll, pitch = s_simPitch, hdg = s_simHdg;
    if (!s_simPoseLocked) {
      roll = 10 + 8 * sinf(s_simT * 0.5f);
      pitch = 6 + 5 * sinf(s_simT * 0.33f + 1.0f);
      hdg = fmodf(128 + s_simT * 3.0f + 360.0f, 360.0f);
      gx = 8 * 0.5f * cosf(s_simT * 0.5f);
      gy = 5 * 0.33f * cosf(s_simT * 0.33f + 1.0f);
      gz = 3.0f;
    }
    float sax, say, saz, smx, smy, smz, sgx, sgy, sgz;
    imuSimGeometry(roll, pitch, hdg, &sax, &say, &saz, &smx, &smy, &smz, &sgx, &sgy, &sgz);
    ax = sax; ay = say; az = saz; mx = smx; my = smy; mz = smz;
    if (s_simPoseLocked) { gx = 0; gy = 0; gz = 0; }
    temp = 31.5f;
    // derive euler directly in sim to keep readouts exact
    g_imu.roll = roll; g_imu.pitch = pitch; g_imu.yaw = hdg;
    q0 = 1; q1 = 0; q2 = 0; q3 = 0; s_fused = true; s_lastPoll = (float)nowSecF;
  } else if (g_imu.hasImu) {
    float ra[3], rg[3];
    if (!readVec(s_accDev, "in_accel", ra) || !readVec(s_gyrDev, "in_anglvel", rg)) {
      g_imu.hasImu = false; g_imu.sim = true; return;
    }
    // ---- IIO units on CardputerZero (bmi270 + bmm150):
    //   in_accel_scale = 0.002394   -> m/s^2 per LSB (divide by 9.80665 to get g)
    //   in_anglvel_scale = 0.001065 -> rad/s per LSB (convert to deg/s for display)
    //   in_magn_scale = 0.000625    -> Gauss per LSB (x100 to get uT)
    // Previously the code looked for per-axis *_x_scale (absent here) and fell back to raw
    // counts, which made |a| ~ 3300 "g" and fired the shake handler every 0.9 s.
    float asx = s_haveAccScale ? s_accScale[0] / 9.80665f : 0.001f;
    float asy = s_haveAccScale ? s_accScale[1] / 9.80665f : 0.001f;
    float asz = s_haveAccScale ? s_accScale[2] / 9.80665f : 0.001f;
    ax = ra[0] * asx; ay = ra[1] * asy; az = ra[2] * asz;
    float gs[3];
    for (int i = 0; i < 3; i++) gs[i] = s_haveGyrScale ? s_gyrScale[i] * 57.29578f : 0.061f;
    gx = rg[0] * gs[0]; gy = rg[1] * gs[1]; gz = rg[2] * gs[2];
    int mount = 1;   // fixed CardputerZero BMI270 mounting: sensor +X=screen down, +Y=screen right, +Z=out of screen
    g_imu.mount = 1;
    if (g_imu.hasMag) {
      float rm[3];
      if (readVec(s_magDev, "in_magn", rm)) {
        float msx = s_haveMagScale ? (s_magScale[0] < 0.05f ? s_magScale[0] * 100.0f : s_magScale[0]) : 0.5f;
        float msy = s_haveMagScale ? (s_magScale[1] < 0.05f ? s_magScale[1] * 100.0f : s_magScale[1]) : 0.5f;
        float msz = s_haveMagScale ? (s_magScale[2] < 0.05f ? s_magScale[2] * 100.0f : s_magScale[2]) : 0.5f;
        mx = rm[0] * msx; my = rm[1] * msy; mz = rm[2] * msz;
      }
    }
    // sensor frame -> body frame (screen: X right, Y up along screen, Z out of screen toward user);
    // calibration offsets/biases are stored in body frame, so rotate first, then subtract.
    applyMount(mount, ax, ay, az);
    applyMount(mount, gx, gy, gz);
    if (g_imu.hasMag) applyMount(mount, mx, my, mz);
    ax -= s_accOff[0]; ay -= s_accOff[1]; az -= s_accOff[2];
    gx -= s_gyrBias[0]; gy -= s_gyrBias[1]; gz -= s_gyrBias[2];
    if (g_imu.hasMag) {
      mx = (mx - s_magOff[0]) * s_magScaleFix[0];
      my = (my - s_magOff[1]) * s_magScaleFix[1];
      mz = (mz - s_magOff[2]) * s_magScaleFix[2];
    }
    // hardware step counter (read at 2 Hz; sysfs open/read is cheap but don't hammer it at 50 Hz)
    if (!s_stepsPath.empty() && nowSecF - s_lastStepsRead > 0.5) {
      s_lastStepsRead = nowSecF;
      std::string sv;
      if (rdText(s_stepsPath, sv)) g_imu.steps = atoi(sv.c_str());
    }
    // temperature: (raw + offset) * scale / 1000  (milli-degree C -> C)
    {
      float traw = 0, tsc = 1.0f, toff = 0;
      if (rdFloat(s_accDev + "/in_temp_raw", traw)) {
        rdFloat(s_accDev + "/in_temp_scale", tsc); rdFloat(s_accDev + "/in_temp_offset", toff);
        temp = (traw + toff) * tsc / 1000.0f;
      }
    }
    // BMM150 raw field on this unit measures ~83 µT before hard-iron calibration (earth field ~50 µT in Guangzhou);
    // keep 10..180 µT as the usable band and flag anomalies outside it.
    float magField = sqrtf(mx * mx + my * my + mz * mz);
    bool useMag = g_imu.hasMag && magField > 10.0f && magField < 180.0f;
    g_imu.magValid = useMag;
    g_imu.magAnomaly = g_imu.hasMag && (magField < 10.0f || magField > 180.0f);
    if (!s_fused) {
      // seed Mahony from gravity + magnetic field so the first frame is already level and north-aligned.
      float an = sqrtf(ax * ax + ay * ay + az * az);
      if (an > 0.1f) {
        float r0 = atan2f(-ax, az);                          // rotation about body Y (right-edge-down)
        float p0 = atan2f(ay, sqrtf(ax * ax + az * az));     // rotation about body X (top-edge-up)
        float yaw0 = 0;
        if (useMag) {
          // horizontal field in body frame -> yaw CCW from magnetic north
          float ux = ax / an, uy = ay / an, uz = az / an;
          float md = mx * ux + my * uy + mz * uz;
          float hx = mx - md * ux, hy = my - md * uy;
          float yawFromMag = atan2f(hy, hx); // Mahony world X = magnetic north; body X angle CCW
          (void)yawFromMag;
        }
        // q = qz(yaw) * qx(p0) * qy(r0)  (body->world, Z up)
        float cz = cosf(yaw0 / 2), sz = sinf(yaw0 / 2);
        float cx = cosf(p0 / 2), sx = sinf(p0 / 2);
        float cy = cosf(r0 / 2), sy = sinf(r0 / 2);
        // qz
        float q0a = cz, q1a = 0, q2a = 0, q3a = sz;
        // qx
        float q0b = cx, q1b = sx, q2b = 0, q3b = 0;
        // qy
        float q0c = cy, q1c = 0, q2c = sy, q3c = 0;
        // a*b
        float a0 = q0a * q0b - q1a * q1b - q2a * q2b - q3a * q3b;
        float a1 = q0a * q1b + q1a * q0b + q2a * q3b - q3a * q2b;
        float a2 = q0a * q2b - q1a * q3b + q2a * q0b + q3a * q1b;
        float a3 = q0a * q3b + q1a * q2b - q2a * q1b + q3a * q0b;
        q0 = a0 * q0c - a1 * q1c - a2 * q2c - a3 * q3c;
        q1 = a0 * q1c + a1 * q0c + a2 * q3c - a3 * q2c;
        q2 = a0 * q2c - a1 * q3c + a2 * q0c + a3 * q1c;
        q3 = a0 * q3c + a1 * q2c - a2 * q1c + a3 * q0c;
      }
      ix = iy = iz = 0;
      s_fused = true;
    }
    mahonyUpdate(gx / 57.29578f, gy / 57.29578f, gz / 57.29578f, ax, ay, az, dt);
    {
      // Estimated "up" (world +Z) direction in the body/screen frame: v = R^T * e_z.
      // Camera frame = (forward, right, down) = (-Z, X, -Y). Using the camera frame avoids the
      // old +90 deg gimbal lock: a device standing upright reads roll = 0, pitch = 0.
      float vx = 2 * (q1 * q3 - q0 * q2), vy = 2 * (q0 * q1 + q2 * q3), vz = q0 * q0 - q1 * q1 - q2 * q2 + q3 * q3;
      float vn = sqrtf(vx * vx + vy * vy + vz * vz);
      if (vn > 0.01f) { vx /= vn; vy /= vn; vz /= vn; }
      float sp = -vz; if (sp > 1) sp = 1; if (sp < -1) sp = -1;
      g_imu.pitch = asinf(sp) * 57.29578f;       // camera elevation, nose-up positive
      g_imu.roll = atan2f(-vx, vy) * 57.29578f;  // roll about boresight, right-wing-down positive
      // Tilt-compensated magnetic heading in the camera frame (camera azimuth, clockwise from magnetic north).
      float an = sqrtf(ax * ax + ay * ay + az * az);
      if (useMag && an > 0.1f) {
        float ux = ax / an, uy = ay / an, uz = az / an;   // body-frame up unit vector
        float mhx = -mz, mhy = mx, mhz = -my;             // magnetic field in camera frame
        float uhx = -uz, uhy = ux, uhz = -uy;             // up in camera frame
        float md = mhx * uhx + mhy * uhy + mhz * uhz;
        float hx = mhx - md * uhx, hy = mhy - md * uhy;   // horizontal field in camera (forward,right)
        float hdg = atan2f(-hy, hx) * 57.29578f;
        hdg = fmodf(hdg + 360.0f * 4, 360.0f);
        g_imu.yaw = hdg;
      } else {
        g_imu.yaw = NAN;
      }
    }
  } else {
    // no IMU and not sim: leave zeros, data marked invalid
    return;
  }
  g_imu.ax = ax; g_imu.ay = ay; g_imu.az = az;
  g_imu.gx = gx; g_imu.gy = gy; g_imu.gz = gz;
  g_imu.mx = mx; g_imu.my = my; g_imu.mz = mz;
  g_imu.temp = temp;
  g_imu.gforce = sqrtf(ax * ax + ay * ay + az * az);
  g_imu.magField = sqrtf(mx * mx + my * my + mz * mz);
  {
    float r = g_imu.roll / 57.29578f, p = g_imu.pitch / 57.29578f;
    float ux = -sinf(r) * cosf(p), uy = cosf(r) * cosf(p), uz = -sinf(p); // body-frame up vector (camera frame angles)
    g_imu.vspeed = (ax * ux + ay * uy + az * uz) - 1.0f;                  // vertical proper accel - 1g
    g_imu.slip = ax + sinf(r) * cosf(p);                                  // lateral (screen right) accel, gravity removed
  }
  g_imu.mount = 1;
  if (g_imu.sim) {
    float mh = g_imu.yaw;
    if (isnan(mh)) mh = 0;
    g_imu.heading = fmodf(mh + g_cfg.declination + 360.0f * 4, 360.0f);
  } else if (!isnan(g_imu.yaw)) {
    g_imu.heading = fmodf(g_imu.yaw + g_cfg.declination + 360.0f * 4, 360.0f);
  } else g_imu.heading = NAN;
  // ---- shake detect: gravity high-pass + gyro corroboration + multi-hit window + cooldown.
  // A single bump cannot trigger it: we need |a| > threshold AND dynamic accel > half of the
  // excess AND gyro > 100 deg/s, seen on at least 2 samples inside 0.6 s, after a 2 s settle
  // window from start-up, then a 1.8 s cooldown. Disabled in calibration wizard and when
  // g_cfg.shakeEnabled is off.
  if (!s_lpInit) { s_agLp[0] = ax; s_agLp[1] = ay; s_agLp[2] = az; s_lpInit = true; }
  {
    const float alpha = 0.08f;
    s_agLp[0] += alpha * (ax - s_agLp[0]); s_agLp[1] += alpha * (ay - s_agLp[1]); s_agLp[2] += alpha * (az - s_agLp[2]);
    float hx = ax - s_agLp[0], hy = ay - s_agLp[1], hz = az - s_agLp[2];
    float hp = sqrtf(hx * hx + hy * hy + hz * hz);
    float gdeg = sqrtf(g_imu.gx * g_imu.gx + g_imu.gy * g_imu.gy + g_imu.gz * g_imu.gz);
    if (!g_imu.sim) {
      if (s_shakeArmAt == 0) s_shakeArmAt = nowSecF + 2.0;
      if (nowSecF >= s_shakeArmAt && calStep() < 0 && g_cfg.imu && g_cfg.shakeEnabled) {
        float over = g_imu.gforce - g_cfg.shakeThresh;
        bool hit = (over > 0) && (hp > over * 0.5f + 0.15f) && (gdeg > 100.0f);
        if (hit) {
          if (s_shakeHits == 0 || nowSecF - s_shakeWinStart > 0.6) { s_shakeWinStart = nowSecF; s_shakeHits = 0; }
          s_shakeHits++;
          if (s_shakeHits >= 2 && nowSecF - s_lastShake > 1.8) {
            s_lastShake = nowSecF; s_shakeEvt = true; s_shakeHits = 0;
          }
        } else if (s_shakeHits > 0 && nowSecF - s_shakeWinStart > 0.6) {
          s_shakeHits = 0;
        }
      }
    }
  }
  calFeed();
}

std::string imuCalibInfo() {
  if (s_calSaved) return "已加载校准 (gyro bias · accel off · mag off)";
  return "未校准（使用原始读数）";
}

// ---------------------------------------------------------------- calibration wizard
static int s_calStep = -1;
static float s_calT = 0;
static int s_calN = 0;
static float s_cGyro[3] = {0, 0, 0};
static float s_cAccMin[3] = {1e9f, 1e9f, 1e9f}, s_cAccMax[3] = {-1e9f, -1e9f, -1e9f};
static float s_cMagMin[3] = {1e9f, 1e9f, 1e9f}, s_cMagMax[3] = {-1e9f, -1e9f, -1e9f};
static double s_calT0 = 0;
static float s_calProgress = 0;
static float s_calNextEvent = 0;

void calStart() {
  s_calStep = 0; s_calN = 0; s_calProgress = 0;
  s_calT0 = (double)nowMs() / 1000.0; s_calNextEvent = 0;
  for (int i = 0; i < 3; i++) { s_cGyro[i] = 0; s_cAccMin[i] = 1e9f; s_cAccMax[i] = -1e9f; s_cMagMin[i] = 1e9f; s_cMagMax[i] = -1e9f; }
}
void calCancel() { s_calStep = -1; s_calProgress = 0; }
int calStep() { return s_calStep; }
float calProgress() { return s_calProgress; }
static double calSec() { return (double)nowMs() / 1000.0; }

void calFeed() {
  if (s_calStep < 0 || s_calStep > 2) return;
  double t = calSec();
  double dur = (s_calStep == 0) ? 3.0 : (s_calStep == 1 ? 4.0 : 4.0);
  double el = t - s_calT0; if (el < 0) el = 0;
  s_calProgress = (float)std::min(1.0, el / dur);
  if (s_calStep == 0) { s_cGyro[0] += g_imu.gx; s_cGyro[1] += g_imu.gy; s_cGyro[2] += g_imu.gz; s_calN++; }
  else if (s_calStep == 1) {
    float v[3] = {g_imu.ax, g_imu.ay, g_imu.az};
    for (int i = 0; i < 3; i++) { if (v[i] < s_cAccMin[i]) s_cAccMin[i] = v[i]; if (v[i] > s_cAccMax[i]) s_cAccMax[i] = v[i]; }
  } else {
    float v[3] = {g_imu.mx, g_imu.my, g_imu.mz};
    for (int i = 0; i < 3; i++) { if (v[i] < s_cMagMin[i]) s_cMagMin[i] = v[i]; if (v[i] > s_cMagMax[i]) s_cMagMax[i] = v[i]; }
  }
  if (s_calProgress >= 1.0f) {
    if (s_calStep == 0 && s_calN > 0) {
      for (int i = 0; i < 3; i++) s_gyrBias[i] = s_cGyro[i] / s_calN;
    } else if (s_calStep == 1) {
      for (int i = 0; i < 3; i++) s_accOff[i] = (s_cAccMin[i] + s_cAccMax[i]) / 2.0f;
    } else if (s_calStep == 2) {
      float range[3];
      for (int i = 0; i < 3; i++) { s_magOff[i] = (s_cMagMin[i] + s_cMagMax[i]) / 2.0f; range[i] = std::max(0.01f, s_cMagMax[i] - s_cMagMin[i]); }
      float avg = (range[0] + range[1] + range[2]) / 3.0f;
      for (int i = 0; i < 3; i++) s_magScaleFix[i] = avg / range[i];
    }
    s_calStep++;
    s_calProgress = s_calStep >= 3 ? 1.0f : 0.0f;
    s_calT0 = t; s_calN = 0;
    for (int i = 0; i < 3; i++) { s_cGyro[i] = 0; s_cAccMin[i] = 1e9f; s_cAccMax[i] = -1e9f; s_cMagMin[i] = 1e9f; s_cMagMax[i] = -1e9f; }
    if (s_calStep >= 3) calSave();
  }
}

bool calSave() {
  cJSON* r = cJSON_CreateObject();
  double gd[3] = {s_gyrBias[0], s_gyrBias[1], s_gyrBias[2]};
  double ad[3] = {s_accOff[0], s_accOff[1], s_accOff[2]};
  double md[3] = {s_magOff[0], s_magOff[1], s_magOff[2]};
  double msd[3] = {s_magScaleFix[0], s_magScaleFix[1], s_magScaleFix[2]};
  cJSON* g = cJSON_CreateDoubleArray(gd, 3);
  cJSON* a = cJSON_CreateDoubleArray(ad, 3);
  cJSON* m = cJSON_CreateDoubleArray(md, 3);
  cJSON* ms = cJSON_CreateDoubleArray(msd, 3);
  cJSON_AddItemToObject(r, "gyroBias", g); cJSON_AddItemToObject(r, "accOff", a);
  cJSON_AddItemToObject(r, "magOff", m); cJSON_AddItemToObject(r, "magScale", ms);
  cJSON_AddNumberToObject(r, "savedAt", (double)nowSec());
  char* s = cJSON_Print(r);
  std::string p = mmxHome() + "/imu_cal.json";
  FILE* f = fopen(p.c_str(), "wb");
  bool ok = false;
  if (f) { fwrite(s, 1, strlen(s), f); fclose(f); ok = true; s_calSaved = true; }
  free(s); cJSON_Delete(r);
  s_calStep = 3;
  return ok;
}