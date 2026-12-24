// 由 tools/gen_fonts.py 自动生成，请勿手改。
// 字体：Ark Pixel Font (SIL OFL 1.1) — 1:1 像素点阵，绘制时仅取 0 / 255。
#pragma once
#include <stdint.h>

struct MmxGlyph {
  uint32_t cp;
  uint32_t off;
  uint8_t w, h;
  int8_t xoff, top;
  uint8_t adv;
};

struct MmxFont {
  const MmxGlyph* glyphs;
  uint16_t count;
  const uint8_t* bitmap;
  uint8_t ascent, descent, lineH;
};

extern const MmxFont mmxF10;
extern const MmxFont mmxF12;
