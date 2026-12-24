// IMU (BMI270 6-axis + optional BMM150 magnetometer) — Mahony 9-axis fusion
#pragma once
#include <stdint.h>
#include <string>

struct ImuView {
  bool hasImu = false;       // accelerometer+gyro present
  bool hasMag = false;       // magnetometer present
  bool sim = false;          // simulated data (no hardware / --sim)
  bool magValid = false;     // magnetometer data usable
  bool magAnomaly = false;
  float ax = 0, ay = 0, az = 0;      // g (includes gravity)
  float gx = 0, gy = 0, gz = 0;      // deg/s
  float mx = 0, my = 0, mz = 0;      // µT
  float temp = 0;                    // °C (if exposed)
  float roll = 0, pitch = 0, yaw = 0; // deg, yaw = magnetic heading (0=N)
  float heading = 0;                 // true heading (mag + declination), 0..360
  float magField = 0;                // µT magnitude
  float gforce = 1.0f;               // |a| in g
  float slip = 0;                    // lateral acceleration proxy (g)
  float vspeed = 0;                  // vertical accel (g, +up)
  // ---- CardputerZero hardware specifics (BMI270 @ i2c-1 0x68, BMM150 on mag bus)
  int mount = 1;                     // 0=0°, 1=-90°, 2=180°, 3=+90° (sensor->body)
  float accRateHz = 0, gyrRateHz = 0, magRateHz = 0; // in_accel/anglvel/magn_sampling_frequency
  int steps = -1;                    // BMI270 hardware step counter (in_steps_input), -1 = unavailable
};

extern ImuView g_imu;
void imuInit(bool forceSim, bool noMag);
void imuPoll(double nowSecF);
void imuSimSetPose(float roll, float pitch, float heading); // for screenshots/demo
bool imuTakeShake();
void imuResetFusion();     // re-seed Mahony filter (e.g. after mount rotation change)
const char* imuMountLabel(int mount);
std::string imuCalibInfo();

// Calibration wizard (3 steps: 0 gyro bias, 1 accel 6-face, 2 mag hard-iron)
void calStart();
void calCancel();
void calFeed();            // call periodically; consumes current sample
int calStep();             // -1 idle, 0..2 running step, 3 done
float calProgress();       // 0..1
bool calSave();