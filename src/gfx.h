// MMX-Zero framebuffer & drawing primitives (RGB565, 320x170)
#pragma once
#include <stdint.h>
#include <string>
#include "app.h"
#include "font/ui_fonts.h"

#define RGB565(r, g, b) (uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))

struct ThemePalette {
  uint16_t bg, stat, card, line, tx, dim, dim2, acc, blue, warn, red, dot, area, up, down;
  const char* name;
};
extern const ThemePalette TH[6];
extern int g_themeIdx;   // 0..5
#define PAL (TH[g_themeIdx])
#define C_BG   (PAL.bg)
#define C_STAT (PAL.stat)
#define C_CARD (PAL.card)
#define C_LINE (PAL.line)
#define C_TX   (PAL.tx)
#define C_DIM  (PAL.dim)
#define C_DIM2 (PAL.dim2)
#define C_ACC  (PAL.acc)
#define C_BLUE (PAL.blue)
#define C_WARN (PAL.warn)
#define C_RED  (PAL.red)
#define C_DOT  (PAL.dot)
#define C_AREA (PAL.area)
#define C_UP   (PAL.up)
#define C_DOWN (PAL.down)

bool gfxOpen(const char* fbdev);
void gfxClose();
void gfxPresent();
uint16_t* gfxBuffer();
void gfxSavePpm(const char* path);

void gfxSetAlpha(int a);   // 255 = opaque (default); lower = draw translucent over what is already there
int gfxAlpha();
void gfxSetShadow(int a);   // >0: every px() also lays a dark outline at +1,+1
int gfxShadow();
void px(int x, int y, uint16_t c);
void fill(int x, int y, int w, int h, uint16_t c);
void rect(int x, int y, int w, int h, uint16_t c);
void hline(int x, int y, int w, uint16_t c);
void vline(int x, int y, int h, uint16_t c);
void line(int x0, int y0, int x1, int y1, uint16_t c, int thick = 1);
void circle(int cx, int cy, int r, uint16_t c);
void fillCircle(int cx, int cy, int r, uint16_t c);
void arc(int cx, int cy, int r, float a0, float a1, uint16_t c, int thick = 1); // deg, 0=east, clockwise on screen
void roundRect(int x, int y, int w, int h, int r, uint16_t c);
void roundRectFill(int x, int y, int w, int h, int r, uint16_t c);
void roundRectFrame(int x, int y, int w, int h, int r, uint16_t c);
void blendPx(int x, int y, uint16_t c, int alpha); // alpha 0..255 over existing buffer
void dimRect(int x, int y, int w, int h, int alpha);

// text: align 0=left 1=center 2=right ; valign 0=top 1=middle 2=baseline-ish
int textW(const MmxFont& f, const std::string& s, int scale = 1);
int drawText(int x, int y, const MmxFont& f, uint16_t c, const std::string& s, int align = 0, int valign = 1, int scale = 1);
std::string truncText(const MmxFont& f, const std::string& s, int maxW);
std::string fmtDur(long long sec);