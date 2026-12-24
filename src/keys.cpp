#include "keys.h"
#include "app.h"
#include <linux/input.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <errno.h>
#include <time.h>

static int s_fd = -1;
static char s_name[64] = {0};
static KeyEv s_q[32];
static int s_qh = 0, s_qt = 0;

static long long monoMs() {
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static bool tryOpen(const char* path) {
  int fd = open(path, O_RDONLY | O_NONBLOCK);
  if (fd < 0) return false;
  s_fd = fd;
  snprintf(s_name, sizeof(s_name), "%s", path);
  // drain stale events
  struct input_event ie;
  while (read(s_fd, &ie, sizeof(ie)) > 0) {}
  return true;
}
static bool isKeyboardDev(const char* path) {
  int fd = open(path, O_RDONLY | O_NONBLOCK);
  if (fd < 0) return false;
  unsigned long bits[(KEY_MAX / (8 * sizeof(long))) + 1];
  memset(bits, 0, sizeof(bits));
  bool ok = ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) >= 0;
  close(fd);
  if (!ok) return false;
  return (bits[KEY_A / (8 * sizeof(long))] >> (KEY_A % (8 * sizeof(long)))) & 1;
}
bool keysOpen(const char* devPath) {
  const char* env = getenv("MMX_KEY_DEV");
  if (devPath && *devPath) { if (strcmp(devPath, "none") == 0) return false; return tryOpen(devPath); }
  if (env && *env) { if (strcmp(env, "none") == 0) return false; return tryOpen(env); }
  const char* cands[4] = {
    "/dev/input/by-path/platform-3f804000.i2c-event",
    "/dev/input/by-id/keyboard",
    NULL, NULL
  };
  for (int i = 0; cands[i]; i++) if (tryOpen(cands[i])) return true;
  // scan /dev/input/event*
  DIR* d = opendir("/dev/input");
  if (d) {
    struct dirent* e;
    while ((e = readdir(d))) {
      if (strncmp(e->d_name, "event", 5) != 0) continue;
      char p[64]; snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
      if (isKeyboardDev(p) && tryOpen(p)) { closedir(d); return true; }
    }
    closedir(d);
  }
  return false;
}
const char* keysDevName() { return s_name; }

bool keysRead(KeyEv& ev) {
  if (s_qh == s_qt) {
    if (s_fd < 0) return false;
    struct input_event ies[16];
    ssize_t n = read(s_fd, ies, sizeof(ies));
    if (n <= 0) return false;
    int cnt = (int)(n / (ssize_t)sizeof(struct input_event));
    long long t = monoMs();
    for (int i = 0; i < cnt; i++) {
      if (ies[i].type != EV_KEY) continue;
      if ((s_qt + 1) % 32 == s_qh) break;
      s_q[s_qt] = {ies[i].code, ies[i].value, t};
      s_qt = (s_qt + 1) % 32;
    }
    if (s_qh == s_qt) return false;
  }
  ev = s_q[s_qh]; s_qh = (s_qh + 1) % 32;
  return true;
}