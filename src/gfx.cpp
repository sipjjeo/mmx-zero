#include "gfx.h"
#include "font/ui_fonts.h"
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <algorithm>

const ThemePalette TH[6] = {
  { RGB565(6,10,16), RGB565(10,17,26), RGB565(15,22,34), RGB565(29,43,60), RGB565(234,242,249), RGB565(150,170,190), RGB565(132,152,174), RGB565(48,230,170), RGB565(80,170,255), RGB565(255,178,44), RGB565(255,92,92), RGB565(40,56,78), RGB565(14,48,42), RGB565(255,92,98), RGB565(37,209,140), "Aurora" },
  { RGB565(4,12,22), RGB565(8,20,32), RGB565(10,28,44), RGB565(24,50,74), RGB565(232,244,252), RGB565(148,178,202), RGB565(130,158,186), RGB565(64,200,255), RGB565(110,165,255), RGB565(255,190,64), RGB565(255,96,96), RGB565(32,62,90), RGB565(14,52,76), RGB565(255,96,102), RGB565(46,204,160), "Ocean" },
  { RGB565(15,11,7), RGB565(25,18,11), RGB565(34,25,15), RGB565(62,45,26), RGB565(250,240,224), RGB565(196,174,146), RGB565(172,152,126), RGB565(255,172,56), RGB565(124,172,255), RGB565(255,198,72), RGB565(255,96,72), RGB565(74,56,34), RGB565(74,48,20), RGB565(255,112,88), RGB565(84,204,128), "Amber" },
  { RGB565(10,8,20), RGB565(18,14,34), RGB565(25,20,46), RGB565(50,40,84), RGB565(240,236,252), RGB565(182,172,210), RGB565(158,148,188), RGB565(176,128,255), RGB565(120,168,255), RGB565(255,184,88), RGB565(255,96,124), RGB565(58,46,98), RGB565(52,38,96), RGB565(255,104,132), RGB565(72,214,164), "Violet" },
  { RGB565(8,8,8), RGB565(16,16,16), RGB565(24,24,24), RGB565(54,54,54), RGB565(245,245,245), RGB565(176,176,176), RGB565(148,148,148), RGB565(240,240,240), RGB565(188,188,188), RGB565(212,212,212), RGB565(255,104,96), RGB565(64,64,64), RGB565(44,44,44), RGB565(255,110,104), RGB565(148,224,172), "Mono" },
  { RGB565(238,232,220), RGB565(228,221,206), RGB565(250,246,238), RGB565(204,195,178), RGB565(38,34,28), RGB565(104,94,80), RGB565(118,108,94), RGB565(16,140,110), RGB565(40,100,200), RGB565(180,112,8), RGB565(200,48,48), RGB565(186,176,160), RGB565(214,232,224), RGB565(200,48,48), RGB565(16,132,104), "Paper" },
};
int g_themeIdx = 0;

static uint16_t s_fb[SCR_W * SCR_H];
static int s_fd = -1;
static void* s_map = NULL;
static size_t s_maplen = 0;
static int s_bpp = 16, s_stride = SCR_W * 2, s_w = SCR_W, s_h = SCR_H;
static bool s_memMode = false;

static const char* findFb() {
  static char name[32];
  FILE* f = fopen("/proc/fb", "r");
  char line[256]; int first = -1, want = -1;
  if (f) {
    while (fgets(line, sizeof(line), f)) {
      int idx; if (sscanf(line, "%d", &idx) != 1) continue;
      if (first < 0) first = idx;
      if (strstr(line, "st7789") || strstr(line, "mipi") || strstr(line, "panel") || strstr(line, "dbid")) { want = idx; break; }
    }
    fclose(f);
  }
  if (want < 0) want = first;
  if (want < 0) return NULL;
  snprintf(name, sizeof(name), "/dev/fb%d", want);
  return name;
}

bool gfxOpen(const char* fbdev) {
  memset(s_fb, 0, sizeof(s_fb));
  if (fbdev && strcmp(fbdev, "none") == 0) { s_memMode = true; return true; }
  const char* dev = (fbdev && *fbdev) ? fbdev : findFb();
  if (!dev) { fprintf(stderr, "no fb\n"); return false; }
  s_fd = open(dev, O_RDWR);
  if (s_fd < 0) { perror("open fb"); return false; }
  struct fb_var_screeninfo vi; struct fb_fix_screeninfo fi;
  if (ioctl(s_fd, FBIOGET_VSCREENINFO, &vi) < 0 || ioctl(s_fd, FBIOGET_FSCREENINFO, &fi) < 0) { perror("ioctl fb"); close(s_fd); s_fd = -1; return false; }
  s_w = vi.xres; s_h = vi.yres; s_bpp = vi.bits_per_pixel; s_stride = fi.line_length; s_maplen = fi.smem_len;
  s_map = mmap(NULL, s_maplen, PROT_READ | PROT_WRITE, MAP_SHARED, s_fd, 0);
  if (s_map == MAP_FAILED) { perror("mmap"); s_map = NULL; close(s_fd); s_fd = -1; return false; }
  return true;
}
void gfxClose() {
  if (s_map && !s_memMode) munmap(s_map, s_maplen);
  if (s_fd >= 0) close(s_fd);
  s_map = NULL; s_fd = -1;
}
uint16_t* gfxBuffer() { return s_fb; }

static inline void blitToMap(const uint16_t* buf) {
  if (s_memMode || !s_map) return;
  int cw = std::min(SCR_W, s_w), ch = std::min(SCR_H, s_h);
  if (s_bpp == 32) {
    uint32_t* px32 = (uint32_t*)s_map;
    for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
      uint16_t c = buf[y * SCR_W + x];
      uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
      px32[y * (s_stride / 4) + x] = ((r << 3) << 16) | ((g << 2) << 8) | (b << 3);
    }
  } else {
    uint16_t* px16 = (uint16_t*)s_map;
    for (int y = 0; y < ch; y++) memcpy((uint8_t*)s_map + y * s_stride, buf + y * SCR_W, cw * 2);
    (void)px16;
  }
}
void gfxPresent() { blitToMap(s_fb); }

void gfxSavePpm(const char* path) {
  FILE* f = fopen(path, "wb"); if (!f) return;
  fprintf(f, "P6\n%d %d\n255\n", SCR_W, SCR_H);
  for (int i = 0; i < SCR_W * SCR_H; i++) {
    uint16_t c = s_fb[i];
    uint8_t r = ((c >> 11) & 31) * 255 / 31, g = ((c >> 5) & 63) * 255 / 63, b = (c & 31) * 255 / 31;
    fputc(r, f); fputc(g, f); fputc(b, f);
  }
  fclose(f);
}

// Global draw alpha: lets the AR HUD be painted translucent straight over the camera image.
int g_drawAlpha = 255;
void gfxSetAlpha(int a) { g_drawAlpha = a < 0 ? 0 : (a > 255 ? 255 : a); }
int gfxAlpha() { return g_drawAlpha; }

int g_shadowAlpha = 0;
void gfxSetShadow(int a) { g_shadowAlpha = a < 0 ? 0 : (a > 255 ? 255 : a); }
int gfxShadow() { return g_shadowAlpha; }

void px(int x, int y, uint16_t c) {
  if ((unsigned)x >= SCR_W || (unsigned)y >= SCR_H) return;
  if (g_shadowAlpha) blendPx(x + 1, y + 1, 0x0000, g_shadowAlpha);   // dark outline: HUD reads on a bright sky
  if (g_drawAlpha >= 255) { s_fb[y * SCR_W + x] = c; return; }
  blendPx(x, y, c, g_drawAlpha);
}
void fill(int x, int y, int w, int h, uint16_t c) {
  int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(SCR_W, x + w), y1 = std::min(SCR_H, y + h);
  if (g_drawAlpha >= 255) {
    for (int j = y0; j < y1; j++) { uint16_t* row = s_fb + j * SCR_W; for (int i = x0; i < x1; i++) row[i] = c; }
    return;
  }
  for (int j = y0; j < y1; j++) for (int i = x0; i < x1; i++) blendPx(i, j, c, g_drawAlpha);
}
void hline(int x, int y, int w, uint16_t c) { fill(x, y, w, 1, c); }
void vline(int x, int y, int h, uint16_t c) { fill(x, y, 1, h, c); }
void rect(int x, int y, int w, int h, uint16_t c) { hline(x, y, w, c); hline(x, y + h - 1, w, c); vline(x, y, h, c); vline(x + w - 1, y, h, c); }

void line(int x0, int y0, int x1, int y1, uint16_t c, int thick) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    if (thick <= 1) px(x0, y0, c);
    else fill(x0 - thick / 2, y0 - thick / 2, thick, thick, c);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

void circle(int cx, int cy, int r, uint16_t c) {
  int x = r, y = 0, err = 1 - r;
  while (x >= y) {
    px(cx + x, cy + y, c); px(cx + y, cy + x, c); px(cx - y, cy + x, c); px(cx - x, cy + y, c);
    px(cx - x, cy - y, c); px(cx - y, cy - x, c); px(cx + y, cy - x, c); px(cx + x, cy - y, c);
    y++; if (err < 0) err += 2 * y + 1; else { x--; err += 2 * (y - x) + 1; }
  }
}
void fillCircle(int cx, int cy, int r, uint16_t c) {
  for (int j = -r; j <= r; j++) { int w = (int)sqrt((double)(r * r - j * j)); hline(cx - w, cy + j, 2 * w + 1, c); }
}
void arc(int cx, int cy, int r, float a0, float a1, uint16_t c, int thick) {
  // angles in degrees, 0 = east, 90 = south (screen y down)
  if (a1 < a0) std::swap(a0, a1);
  float step = std::max(0.8f, 180.0f / (3.14159f * std::max(1, r)));
  for (float a = a0; a <= a1; a += step) {
    int x = cx + (int)lroundf(r * cosf(a * 3.14159f / 180.0f));
    int y = cy + (int)lroundf(r * sinf(a * 3.14159f / 180.0f));
    if (thick <= 1) px(x, y, c); else fillCircle(x, y, thick / 2, c);
  }
}

void roundRectFill(int x, int y, int w, int h, int r, uint16_t c) {
  if (r <= 0) { fill(x, y, w, h, c); return; }
  fill(x + r, y, w - 2 * r, h, c); fill(x, y + r, r, h - 2 * r, c); fill(x + w - r, y + r, r, h - 2 * r, c);
  int rr = r * r;
  for (int j = 0; j < r; j++) {
    int dx = (int)sqrt((double)(rr - (r - 1 - j) * (r - 1 - j)));
    hline(x + r - 1 - dx, y + j, dx + 1, c); hline(x + w - r, y + j, dx + 1, c);
    hline(x + r - 1 - dx, y + h - 1 - j, dx + 1, c); hline(x + w - r, y + h - 1 - j, dx + 1, c);
  }
}
void roundRect(int x, int y, int w, int h, int r, uint16_t c) {
  // outline via filled diff: simple approach – draw corners as arcs and lines
  hline(x + r, y, w - 2 * r, c); hline(x + r, y + h - 1, w - 2 * r, c);
  vline(x, y + r, h - 2 * r, c); vline(x + w - 1, y + r, h - 2 * r, c);
  arc(x + r, y + r, r, 180, 270, c); arc(x + w - 1 - r, y + r, r, 270, 360, c);
  arc(x + r, y + h - 1 - r, r, 90, 180, c); arc(x + w - 1 - r, y + h - 1 - r, r, 0, 90, c);
}
void roundRectFrame(int x, int y, int w, int h, int r, uint16_t c) { roundRect(x, y, w, h, r, c); }

void blendPx(int x, int y, uint16_t c, int alpha) {
  if ((unsigned)x >= SCR_W || (unsigned)y >= SCR_H || alpha <= 0) return;
  uint16_t* q = &s_fb[y * SCR_W + x];
  if (alpha >= 255) { *q = c; return; }
  // 565-space blend with a single >>8 per channel: 3x cheaper than the old /255-on-888 path,
  // which matters because every HUD pixel is now drawn twice (dark outline + translucent ink).
  uint16_t d = *q;
  int ia = 255 - alpha;
  int r = ((((c >> 11) & 31) * alpha) + ((((d >> 11) & 31)) * ia)) >> 8;
  int g = ((((c >> 5) & 63) * alpha) + ((((d >> 5) & 63)) * ia)) >> 8;
  int b = (((c & 31) * alpha) + ((d & 31) * ia)) >> 8;
  if (r > 31) r = 31; if (g > 63) g = 63; if (b > 31) b = 31;
  *q = (uint16_t)((r << 11) | (g << 5) | b);
}
void dimRect(int x, int y, int w, int h, int alpha) {
  int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(SCR_W, x + w), y1 = std::min(SCR_H, y + h);
  for (int j = y0; j < y1; j++) for (int i = x0; i < x1; i++) {
    uint16_t d = s_fb[j * SCR_W + i];
    int k = 255 - alpha;
    int r = (((d >> 11) & 31) * k) >> 8, g = (((d >> 5) & 63) * k) >> 8, b = ((d & 31) * k) >> 8;
    s_fb[j * SCR_W + i] = (uint16_t)((r << 11) | (g << 5) | b);
  }
}

// ---------------------------------------------------------------- text engine

static const MmxGlyph* findGlyph(const MmxFont& f, uint32_t cp) {
  int lo = 0, hi = f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    uint32_t g = f.glyphs[mid].cp;
    if (g == cp) return &f.glyphs[mid];
    if (g < cp) lo = mid + 1; else hi = mid - 1;
  }
  return NULL;
}

static uint32_t nextCp(const std::string& s, size_t& i) {
  uint8_t c = (uint8_t)s[i];
  if (c < 0x80) { i++; return c; }
  if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) { uint32_t r = ((c & 0x1F) << 6) | ((uint8_t)s[i + 1] & 0x3F); i += 2; return r; }
  if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) { uint32_t r = ((c & 0x0F) << 12) | (((uint8_t)s[i + 1] & 0x3F) << 6) | ((uint8_t)s[i + 2] & 0x3F); i += 3; return r; }
  if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) { uint32_t r = ((c & 0x07) << 18) | (((uint8_t)s[i + 1] & 0x3F) << 12) | (((uint8_t)s[i + 2] & 0x3F) << 6) | ((uint8_t)s[i + 3] & 0x3F); i += 4; return r; }
  i++; return '?';
}

// ---- built-in fallback glyphs for symbols absent from the pixel fonts (degree, micro, arrows, check, circled digits)
static int fallbackAdv(uint32_t cp) {
  switch (cp) {
    case 0x00B0: return 6; case 0x00B5: return 7; case 0x2013: return 6;
    case 0x2460: case 0x2461: case 0x2462: return 11;
    case 0x25B2: case 0x25BC: return 10; case 0x25C0: case 0x25B6: return 8; case 0x25B8: return 5;
    case 0x2713: return 10; case 0x2717: return 9; case 0xFF1F: return 10;
    default: return 0;
  }
}
static int drawFallback(int x, int baseY, uint16_t c, uint32_t cp, int scale) {
  auto P = [&](int dx, int dy) { if (scale == 1) px(x + dx, baseY + dy, c); else fill(x + dx * scale, baseY + dy * scale, scale, scale, c); };
  switch (cp) {
    case 0x00B0: circle(x + 3, baseY - 6, 2, c); if (scale > 1) { fillCircle(x + 3, baseY - 6, 1, c); } return fallbackAdv(cp) * scale;
    case 0x00B5: {
      static const char* rows[9] = {"#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".####", "#....", "#...."};
      for (int r = 0; r < 9; r++) for (int k = 0; k < 5; k++) if (rows[r][k] == '#') P(k, -7 + r);
      return fallbackAdv(cp) * scale;
    }
    case 0x2013: for (int k = 1; k < 6; k++) P(k, -3); return fallbackAdv(cp) * scale;
    case 0x2460: case 0x2461: case 0x2462: {
      circle(x + 4, baseY - 3, 4, c);
      static const char* d1[5] = {".#.", "##.", ".#.", ".#.", "###"};
      static const char* d2[5] = {"##.", "..#", ".#.", "#..", "###"};
      static const char* d3[5] = {"##.", "..#", ".#.", "..#", "##."};
      const char** d = cp == 0x2460 ? d1 : (cp == 0x2461 ? d2 : d3);
      for (int r = 0; r < 5; r++) for (int k = 0; k < 3; k++) if (d[r][k] == '#') P(3 + k, -6 + r);
      return fallbackAdv(cp) * scale;
    }
    case 0x25B2: for (int i = 0; i < 5; i++) for (int k = 0; k <= 2 * i; k++) P(4 - i + k, -6 + i); return fallbackAdv(cp) * scale;
    case 0x25BC: for (int i = 0; i < 5; i++) for (int k = 0; k < 9 - 2 * i; k++) P(i + k, -6 + i); return fallbackAdv(cp) * scale;
    case 0x25C0: for (int i = 0; i < 5; i++) for (int k = 0; k < 2 * i + 1; k++) P(1 + i, -4 - i + k); return fallbackAdv(cp) * scale;
    case 0x25B6: for (int i = 0; i < 5; i++) for (int k = 0; k < 2 * i + 1; k++) P(5 - i, -4 - i + k); return fallbackAdv(cp) * scale;
    case 0x25B8: for (int i = 0; i < 3; i++) for (int k = 0; k < 2 * i + 1; k++) P(2 + i, -4 - i + k); return fallbackAdv(cp) * scale;
    case 0x2713:
      line(x + 1, baseY - 4, x + 3, baseY - 1, c); line(x + 3, baseY - 1, x + 8, baseY - 8, c);
      return fallbackAdv(cp) * scale;
    case 0x2717:
      for (int i = 0; i < 7; i++) { P(1 + i, -7 + i); P(7 - i, -7 + i); }
      return fallbackAdv(cp) * scale;
    case 0xFF1F: return 9 * scale + drawText(x, baseY, mmxF10, c, "?", 0, 2, scale);
    default: return 0;
  }
}

static const MmxGlyph* pickGlyph(const MmxFont& f, uint32_t cp, const MmxFont*& used, bool& ok) {
  ok = false;
  const MmxGlyph* g = findGlyph(f, cp);
  if (g && (g->w > 0 || g->h > 0 || cp == ' ')) { used = &f; ok = true; return g; }
  if (&f != &mmxF10) {
    g = findGlyph(mmxF10, cp);
    if (g && (g->w > 0 || g->h > 0 || cp == ' ')) { used = &mmxF10; ok = true; return g; }
  }
  return NULL;
}

int textW(const MmxFont& f, const std::string& s, int scale) {
  int w = 0; size_t i = 0;
  while (i < s.size()) {
    uint32_t cp = nextCp(s, i); const MmxFont* uf; bool ok;
    const MmxGlyph* g = pickGlyph(f, cp, uf, ok);
    if (ok && g) w += g->adv; else w += fallbackAdv(cp);
  }
  return w * scale;
}

int drawText(int x, int y, const MmxFont& f, uint16_t c, const std::string& s, int align, int valign, int scale) {
  int tw = textW(f, s, scale);
  int ox = x;
  if (align == 1) ox = x - tw / 2; else if (align == 2) ox = x - tw;
  int baseY;
  if (valign == 0) baseY = y + f.ascent * scale;                       // top of line box edge
  else if (valign == 2) baseY = y;                                     // baseline
  else baseY = y - (f.lineH * scale) / 2 + f.ascent * scale;           // middle of line box
  size_t i = 0;
  while (i < s.size()) {
    uint32_t cp = nextCp(s, i);
    const MmxFont* uf = &f; bool ok;
    const MmxGlyph* g = pickGlyph(f, cp, uf, ok);
    if (!ok || !g) { ox += drawFallback(ox, baseY, c, cp, scale); continue; }
    int gx = ox + g->xoff * scale;
    int gy = baseY - g->top * scale;
    const uint8_t* bmp = uf->bitmap + g->off;
    for (int row = 0; row < g->h; row++) for (int col = 0; col < g->w; col++) {
      if (bmp[row * g->w + col] > 127) {
        if (scale == 1) px(gx + col, gy + row, c);
        else fill(gx + col * scale, gy + row * scale, scale, scale, c);
      }
    }
    ox += g->adv * scale;
  }
  return ox;
}

std::string truncText(const MmxFont& f, const std::string& s, int maxW) {
  if (textW(f, s) <= maxW) return s;
  std::string out; size_t i = 0;
  int ell = textW(f, "…");
  while (i < s.size()) {
    size_t st = i; uint32_t cp = nextCp(s, i);
    std::string ch = s.substr(st, i - st);
    if (textW(f, out + ch) + ell > maxW) break;
    out += ch;
  }
  return out + "…";
}

std::string fmtDur(long long sec) {
  if (sec < 0) sec = 0;
  char b[32];
  if (sec >= 86400) snprintf(b, sizeof(b), "%lld天%lld时", sec / 86400, (sec % 86400) / 3600);
  else if (sec >= 3600) snprintf(b, sizeof(b), "%lld时%02lld分", sec / 3600, (sec % 3600) / 60);
  else snprintf(b, sizeof(b), "%lld分%02lld秒", sec / 60, sec % 60);
  return b;
}