#include "camera.h"
#include "gfx.h"
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <chrono>

// CardputerZero IMX219 pipeline.
//
// IMPORTANT: the sensor's 640x480 mode is NOT full-field — libcamera reads only a
// (1000,752)/1280x960 window of the 3280x2464 pixel array, i.e. ~39% of the frame in
// each axis. That is why the old AR view felt like a telephoto crop. We now force the
// full-array 1640x1232 binned mode (100% of the sensor, 81 fps capable) and let the ISP
// scale it down to 640x480 I420 on stdout; the app then area-averages to the 320x170 panel.
static const int SRC_W = 640, SRC_H = 480;
static const int SRC_FRAME = SRC_W * SRC_H * 3 / 2;      // 460800 bytes (I420)
static const int RING_FRAMES = 2;   // keep latency low: backlog is dropped, newest frame wins
static const char* CAM_BIN = "/usr/bin/rpicam-vid";

static bool s_enabled = false, s_running = false, s_haveFrame = false;
static pid_t s_pid = -1;
static int s_pipe = -1;
static unsigned char* s_ring = NULL;                      // ring buffer (lazy, 1.4 MB)
static int s_ringLen = 0;
static uint16_t s_frame[SCR_W * SCR_H];
static float s_acc[SCR_W];
static float s_row[SCR_W];
static uint8_t s_vig[SCR_W * SCR_H];                      // vignette LUT (0..255)
static uint8_t s_lut[256];                                // tone LUT: lifts shadows for a bright AR view
static bool s_vigInit = false;
static char s_devName[64] = "imx219";
static double s_fpsT0 = 0;
static int s_fpsCnt = 0;
static float s_fps = 0;

bool camAvailable() { return access(CAM_BIN, X_OK) == 0; }
bool camEnabled() { return s_enabled; }
bool camHasFrame() { return s_haveFrame; }
const char* camDevName() { return s_devName; }
float camFps() { return s_fps; }

static void stopProc() {
  if (s_pid > 0) {
    kill(s_pid, SIGTERM);
    int st = 0; bool done = false;
    for (int i = 0; i < 25; i++) { if (waitpid(s_pid, &st, WNOHANG) == s_pid) { done = true; break; } usleep(20000); }
    if (!done) { kill(s_pid, SIGKILL); waitpid(s_pid, &st, 0); }
    s_pid = -1;
  }
  if (s_pipe >= 0) { close(s_pipe); s_pipe = -1; }
  s_running = false; s_ringLen = 0; s_haveFrame = false; s_fps = 0;
}

static bool startProc() {
  if (s_running) return true;
  if (!camAvailable()) { fprintf(stderr, "cam: %s not found (IMX219 pipeline unavailable)\n", CAM_BIN); return false; }
  if (!s_ring) {
    s_ring = (unsigned char*)malloc((size_t)SRC_FRAME * RING_FRAMES);
    if (!s_ring) return false;
  }
  int pfd[2];
  if (pipe(pfd) != 0) return false;
  pid_t pid = fork();
  if (pid < 0) { close(pfd[0]); close(pfd[1]); return false; }
  if (pid == 0) {
    int dn = open("/dev/null", O_RDONLY);
    if (dn >= 0) { dup2(dn, STDIN_FILENO); if (dn > 2) close(dn); }
    dup2(pfd[1], STDOUT_FILENO);
    int de = open("/dev/null", O_WRONLY);
    if (de >= 0) { dup2(de, STDERR_FILENO); if (de > 2) close(de); }
    close(pfd[0]); close(pfd[1]);
    execl(CAM_BIN, "rpicam-vid", "--nopreview", "--inline", "--codec", "yuv420",
          "--mode", "1640:1232", "--width", "640", "--height", "480",
          "--framerate", "30", "--timeout", "0", "--denoise", "cdn_fast",
          "--ev", "0.35", "--contrast", "1.06",
          "--saturation", "1.12", "--sharpness", "1.25",
          "--output", "-", (char*)NULL);
    _exit(127);
  }
  close(pfd[1]);
  int fl = fcntl(pfd[0], F_GETFL, 0);
  if (fl >= 0) fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);
  s_pid = pid; s_pipe = pfd[0]; s_running = true; s_ringLen = 0; s_haveFrame = false;
  s_fpsT0 = 0; s_fpsCnt = 0;
  fprintf(stderr, "cam: rpicam-vid started (full-array 1640x1232 -> 640x480 I420@25, pid %d)\n", (int)pid);
  return true;
}

void camInit(const char* dev) {
  if (dev && *dev) snprintf(s_devName, sizeof(s_devName), "%s", dev);
  s_enabled = false; s_haveFrame = false; s_ringLen = 0;
  if (!camAvailable()) fprintf(stderr, "cam: %s not found - HUD AR background disabled\n", CAM_BIN);
  else fprintf(stderr, "cam: ready (%s, libcamera IMX219 CSI-2 via rpicam-vid, full-array mode)\n", CAM_BIN);
}

bool camToggle() {
  if (!camAvailable()) return false;
  s_enabled = !s_enabled;
  if (!s_enabled) stopProc();
  return s_enabled;
}

static inline void yuv2rgb(int y, int u, int v, int& r, int& g, int& b) {
  int c = y - 16, d = u - 128, e = v - 128;
  r = (298 * c + 409 * e + 128) >> 8;
  g = (298 * c - 100 * d - 208 * e + 128) >> 8;
  b = (298 * c + 516 * d + 128) >> 8;
  if (r < 0) r = 0; if (r > 255) r = 255;
  if (g < 0) g = 0; if (g > 255) g = 255;
  if (b < 0) b = 0; if (b > 255) b = 255;
}

static void buildToneLut() {
  // gamma 0.80 + mild gain: indoors stays usable, the AR window reads like a viewfinder
  for (int i = 0; i < 256; i++) {
    float v = (float)i / 255.0f;
    v = powf(v, 0.86f) * 1.02f;
    if (v > 1.0f) v = 1.0f;
    s_lut[i] = (uint8_t)(v * 255.0f + 0.5f);
  }
  s_lut[0] = 0;
}

static void buildVignette() {
  buildToneLut();
  // soft optical vignette: corners -28%, edges -8%. Makes the AR window feel like a lens.
  const float cx = (SCR_W - 1) * 0.5f, cy = (SCR_H - 1) * 0.5f;
  const float inv = 1.0f / sqrtf(cx * cx + cy * cy);
  for (int y = 0; y < SCR_H; y++) {
    for (int x = 0; x < SCR_W; x++) {
      float dx = (x - cx) * inv * 1.02f, dy = (y - cy) * inv * 1.02f;
      float r2 = dx * dx + dy * dy;
      float k = 1.0f - 0.17f * r2 * r2 - 0.04f * r2;
      if (k < 0.55f) k = 0.55f;
      s_vig[y * SCR_W + x] = (uint8_t)(k * 255.0f);
    }
  }
  s_vigInit = true;
}

// Area-average the 640x480 I420 frame down to the 320x170 panel.
//  camFov 0 = standard (aspect-correct, 340 of 480 rows), 1 = wide (all 480 rows, squeezed),
//         2 = natural (400 rows, mild squeeze)
//  camRot180 fixes the upside-down IMX219 module, camMirrorH flips left/right,
//  camGrade 1/2 renders an amber / night-vision monochrome HUD image.
static void convertFrame(const unsigned char* yuv) {
  const unsigned char* Y = yuv;
  const unsigned char* U = yuv + SRC_W * SRC_H;
  const unsigned char* V = U + (SRC_W / 2) * (SRC_H / 2);
  int span = SRC_H;
  if (g_cfg.camFov == 0) span = 340;
  else if (g_cfg.camFov == 2) span = 400;
  if (span > SRC_H) span = SRC_H;
  const float top = (SRC_H - span) * 0.5f;
  const float step = (float)span / (float)SCR_H;
  const bool rot = g_cfg.camRot180, mir = g_cfg.camMirrorH;
  const bool flipX = rot ^ mir;
  const int grade = g_cfg.camGrade;
  const int chW = SRC_W / 2, chH = SRC_H / 2;

  for (int oy = 0; oy < SCR_H; oy++) {
    float a = top + oy * step, b = a + step;
    if (rot) { float na = (float)SRC_H - b, nb = (float)SRC_H - a; a = na; b = nb; }
    int i0 = (int)floorf(a), i1 = (int)ceilf(b);
    if (i0 < 0) i0 = 0;
    if (i1 > SRC_H) i1 = SRC_H;
    for (int x = 0; x < SCR_W; x++) s_acc[x] = 0.0f;
    float wsum = 0.0f;
    for (int y = i0; y < i1; y++) {
      float w = (b < (float)(y + 1) ? b : (float)(y + 1)) - (a > (float)y ? a : (float)y);
      if (w <= 0.0f) continue;
      wsum += w;
      const unsigned char* yr = Y + (size_t)y * SRC_W;
      if (flipX) {
        int base = SRC_W - 2;
        for (int x = 0; x < SCR_W; x++, base -= 2) s_acc[x] += w * (float)(yr[base] + yr[base + 1]);
      } else {
        for (int x = 0, c2 = 0; x < SCR_W; x++, c2 += 2) s_acc[x] += w * (float)(yr[c2] + yr[c2 + 1]);
      }
    }
    if (wsum <= 0.0f) wsum = 1.0f;
    const float k = 1.0f / (wsum * 2.0f);
    for (int x = 0; x < SCR_W; x++) s_row[x] = s_acc[x] * k;

    // unsharp + gentle contrast: gives the "crisp glass" look instead of a blurry webcam
    float a0 = s_row[0], a1 = s_row[SCR_W - 1];
    float prev = a0;
    for (int x = 0; x < SCR_W; x++) {
      float cur = s_row[x];
      float nxt = (x + 1 < SCR_W) ? s_row[x + 1] : a1;
      float sh = cur + 0.42f * (cur - 0.5f * (prev + nxt));
      sh = 116.0f + (sh - 116.0f) * 1.12f;
      sh = sh * 1.06f + 6.0f;                    // gentle lift: indoor scenes stay readable under the HUD
      prev = cur;
      s_acc[x] = sh;
    }

    int cmid = (int)((a + b) * 0.5f) >> 1;
    if (cmid < 0) cmid = 0;
    if (cmid > chH - 1) cmid = chH - 1;
    const unsigned char* ur = U + (size_t)cmid * chW;
    const unsigned char* vr = V + (size_t)cmid * chW;
    uint16_t* out = &s_frame[oy * SCR_W];
    const uint8_t* vg = &s_vig[oy * SCR_W];
    for (int x = 0; x < SCR_W; x++) {
      int cx = flipX ? (chW - 1 - x) : x;
      int yv = (int)s_acc[x];
      if (yv < 0) yv = 0; if (yv > 255) yv = 255;
      int r, g, b;
      const int lt = s_lut[yv];
      if (grade == 0) {
        yuv2rgb(yv, ur[cx], vr[cx], r, g, b);
        r = s_lut[r]; g = s_lut[g]; b = s_lut[b];
      } else if (grade == 1) {
        // P43 amber combiner: warm monochrome, the classic fighter HUD film
        int l = lt; r = l; g = (l * 72) / 100; b = (l * 24) / 100;
      } else if (grade == 2) {
        // night vision (NVG): green phosphor, lifted shadows
        int l = (lt * 112) / 100; if (l > 255) l = 255;
        r = (l * 34) / 100; g = l; b = (l * 44) / 100;
      } else if (grade == 3) {
        // LLLTV cold blue: low-light TV sensor look
        int l = lt; r = (l * 58) / 100; g = (l * 84) / 100; b = l;
      } else {
        // white-hot thermal: pure luminance, extra contrast
        int l = lt; l = 128 + (l - 128) * 118 / 100; if (l < 0) l = 0; if (l > 255) l = 255;
        r = l; g = l; b = l;
      }
      int k2 = vg[x];
      r = r * k2 >> 8; g = g * k2 >> 8; b = b * k2 >> 8;
      out[x] = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    }
  }
}

void camPoll(bool active) {
  if (!s_enabled) return;
  if (!active) { if (s_running) stopProc(); return; }
  if (!s_running) { startProc(); return; }
  if (s_pipe < 0 || !s_ring) return;
  const int cap = SRC_FRAME * RING_FRAMES;
  for (int guard = 0; guard < 8; guard++) {
    int space = cap - s_ringLen;
    if (space <= 0) break;
    ssize_t n = read(s_pipe, s_ring + s_ringLen, (size_t)space);
    if (n > 0) { s_ringLen += (int)n; }
    else if (n == 0) {
      fprintf(stderr, "cam: rpicam-vid exited (EOF)\n");
      stopProc(); return;
    } else {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
      fprintf(stderr, "cam: read error %d (errno=%d)\n", (int)n, errno);
      stopProc(); return;
    }
  }
  if (s_ringLen >= SRC_FRAME) {
    int nf = s_ringLen / SRC_FRAME;
    const unsigned char* f = s_ring + (size_t)(nf - 1) * SRC_FRAME;   // newest frame, drop the backlog
    if (!s_vigInit) buildVignette();
    convertFrame(f);
    s_haveFrame = true;
    int rest = s_ringLen - nf * SRC_FRAME;
    if (rest > 0) memmove(s_ring, s_ring + (size_t)nf * SRC_FRAME, (size_t)rest);
    s_ringLen = rest;
    s_fpsCnt++;
    double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (s_fpsT0 <= 0) s_fpsT0 = now;
    else if (now - s_fpsT0 >= 1.0) {
      s_fps = (float)(s_fpsCnt / (now - s_fpsT0));
      s_fpsT0 = now; s_fpsCnt = 0;
    }
  }
}

void camDrawDimmed(int dim) {
  if (!s_haveFrame) return;
  int keep = 255 - dim;
  if (keep < 0) keep = 0;
  if (keep >= 255) { memcpy(gfxBuffer(), s_frame, sizeof(s_frame)); return; }   // no-dim fast path
  uint16_t* fb = gfxBuffer();
  const int n = SCR_W * SCR_H;
  for (int i = 0; i < n; i++) {
    uint16_t c = s_frame[i];
    fb[i] = (uint16_t)((((((c >> 11) & 31) * keep) >> 8) << 11) | (((((c >> 5) & 63) * keep) >> 8) << 5) | (((c & 31) * keep) >> 8));
  }
}

void camSaveFrame(const char* path) {
  if (!s_haveFrame) return;
  FILE* f = fopen(path, "wb");
  if (!f) return;
  fprintf(f, "P6\n%d %d\n255\n", SCR_W, SCR_H);
  for (int i = 0; i < SCR_W * SCR_H; i++) {
    uint16_t c = s_frame[i];
    unsigned char p[3];
    int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    p[0] = (unsigned char)((r << 3) | (r >> 2));
    p[1] = (unsigned char)((g << 2) | (g >> 4));
    p[2] = (unsigned char)((b << 3) | (b >> 2));
    fwrite(p, 1, 3, f);
  }
  fclose(f);
}
