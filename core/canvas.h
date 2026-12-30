// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Canvas: portable drawing into an RGB565 pixel buffer. No hardware or Arduino dependencies, so the same code runs on
// the device and in the desktop simulator.
//
// Coordinates are "logical": (0,0) is the top-left as the viewer sees the screen. A canvas covers the full width but only
// a band of rows [y0, y0+rows), so the device can draw a frame in strips without holding a whole framebuffer in RAM. The
// simulator simply uses one band of 360 rows. Everything clips to the band.
#pragma once
#include <stddef.h>
#include <stdint.h>

// The code that runs most goes in the device's fast memory, where it does not have to be fetched from flash.
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#define HOT IRAM_ATTR
#else
#define HOT
#endif

namespace rm {

constexpr int SCREEN_W = 360, SCREEN_H = 360;
constexpr float CENTRE = 179.5f;          // centre of the round screen in pixel coordinates

typedef uint16_t Color;                   // RGB565, native byte order
constexpr Color rgb(int r, int g, int b) { return (Color)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)); }

// What is drawn where, so a frame need only redraw the parts of the screen that differ from the last one. The screen is
// divided into cells. A first pass over the frame draws nothing: each shape mixes a checksum of itself into every cell it
// might touch. A cell whose checksum is the same as last time would come out the same, so it can be left alone.
constexpr int CELL_W = 20, CELL_H = 40, CELLS_X = SCREEN_W / CELL_W, CELLS_Y = SCREEN_H / CELL_H;

static inline uint32_t mixIn(uint32_t h, uint32_t v) { return (((h << 13) | (h >> 19)) ^ v) * 0x9E3779B1u; }
uint32_t mixFloat(uint32_t h, float v);
uint32_t mixBytes(uint32_t h, const void *p, size_t n);

// Which columns of a strip a cell tall have changed since they were last sent. Each slice, a few columns wide, has a
// checksum. Starting a block costs the panel about as much as sending a few slices, so a small gap is sent as well.
constexpr int SLICE_W = 4, SLICES_PER_CELL = CELL_W / SLICE_W, SLICES_X = SCREEN_W / SLICE_W, SPAN_GAP = 4;
static_assert(CELL_W % SLICE_W == 0, "slices divide a cell evenly");
struct Span { int16_t x0, x1; };                                // columns, inclusive
uint32_t sliceSum(const uint16_t *strip, int sx);
// Looks at the cells with a bit in `drawn` and brings `sums` (SLICES_X of them) up to date. Fills in out, which needs
// room for CELLS_X * 2 spans, and returns how many there are. With `all`, everything drawn counts as changed.
int changedSpans(const uint16_t *strip, uint32_t drawn, uint32_t *sums, bool all, Span *out);

// v / 255 for v in 0..65534, without a divide (checked for every value)
static inline int div255(int v) { return (v + 1 + (v >> 8)) >> 8; }
// c over d at a/255, rounded
static inline Color mix(Color d, Color c, int a) {
  int ia = 255 - a;
  int r = div255((d >> 11) * ia + (c >> 11) * a + 127);
  int g = div255(((d >> 5) & 63) * ia + ((c >> 5) & 63) * a + 127);
  int b = div255((d & 31) * ia + (c & 31) * a + 127);
  return (Color)((r << 11) | (g << 5) | b);
}

struct CellPlan {
  uint32_t now[CELLS_Y][CELLS_X], last[CELLS_Y][CELLS_X];
  uint32_t dirty[CELLS_Y];                                      // a bit for each cell across, set if it has to be drawn
  bool all = true;                                              // the next frame is drawn whole whatever the checksums say

  void begin();                                                 // before the first pass
  void touch(int x0, int y0, int x1, int y1, uint32_t h);       // a shape within these corners (inclusive)
  void finish();                                                // after it: works out dirty
  bool hits(int x0, int y0, int x1, int y1) const;              // does anything within these corners have to be drawn?
};

// While the sweep line is over a shape, the shape has two colours: its own where the line has passed, `dark` where it has
// yet to. (sx, sy) is the unit vector along the line from the centre.
struct Split {
  float sx, sy;
  Color dark;
  bool ahead(int x, int y) const { return sx * (y - CENTRE) - sy * (x - CENTRE) > 0; }
};

struct Canvas {
  uint16_t *px = nullptr;                 // SCREEN_W * rows pixels
  int y0 = 0, rows = 0;
  CellPlan *record = nullptr;             // set for the first pass: note the shapes, draw nothing (px is not used)
  const CellPlan *plan = nullptr;         // set when drawing only the cells that need it; the others are left as rubbish

  const Split *split = nullptr;           // set while drawing a shape the sweep line is over (lines, discs, text and blend)
  Color at(int x, int y, Color c) const { return __builtin_expect(split != nullptr, 0) && split->ahead(x, y) ? split->dark : c; }

  Canvas(uint16_t *buf, int band_y0, int band_rows) : px(buf), y0(band_y0), rows(band_rows) {}

  // For the first pass over a frame; see CellPlan.
  explicit Canvas(CellPlan &p) : y0(0), rows(SCREEN_H), record(&p) {}

  // Every shape asks this first, with the corners it stays within (inclusive) and a checksum of all that decides how it
  // looks. True if there is nothing to draw: it has been recorded instead, or it only touches cells that are unchanged.
  bool skip(int x0, int top, int x1, int bottom, uint32_t h) const {
    if (record) {
      if (split) h = mixFloat(mixFloat(mixIn(h, split->dark), split->sx), split->sy);
      record->touch(x0, top, x1, bottom, h);
      return true;
    }
    return plan && !plan->hits(x0, top < y0 ? y0 : top, x1, bottom >= y0 + rows ? y0 + rows - 1 : bottom);
  }

  bool hasRow(int y) const { return y >= y0 && y < y0 + rows; }
  uint16_t *row(int y) { return px + (y - y0) * SCREEN_W; }   // caller checks hasRow

  void pixel(int x, int y, Color c);
  void blend(int x, int y, Color c, int alpha) {               // alpha 0..255; inline, as it is called for every pixel
    if (record) { if (alpha > 0) skip(x, y, x, y, mixIn(mixIn(2, c), (uint32_t)alpha)); return; }
    if (alpha <= 0 || x < 0 || x >= SCREEN_W || !hasRow(y)) return;
    uint16_t *p = row(y) + x;
    c = at(x, y, c);
    *p = alpha >= 255 ? c : mix(*p, c, alpha);
  }
  void fill(Color c);
  void rect(int x, int y, int w, int h, Color c);
  void blendRect(int x, int y, int w, int h, Color c, int alpha);
  void line(float x0, float y0, float x1, float y1, Color c, int alpha = 255);  // anti-aliased
  void ring(float cx, float cy, float r, Color c);             // anti-aliased 1 px circle outline
  void disc(float cx, float cy, float r, Color c);             // anti-aliased filled circle
  void triangle(float ax, float ay, float bx, float by, float cx, float cy, Color c);   // filled

  // Text in the current font (see font.h) at size 1 (small), 2 (medium) or 3 (large); y is the top of the line.
  // Transparent background. The byte 0xF8 is the degree sign.
  void text(int x, int y, const char *s, int size, Color c);
  void textCentred(int cx, int y, const char *s, int size, Color c);
  static int textWidth(const char *s, int size);
};

extern int glyph_mode;                // 0 packed font bitmaps, 1 decoded runs (same picture), 2 runs with a 5-bit blend
extern void *(*glyph_alloc)(size_t);  // where the runs go (PSRAM on the device)

}  // namespace rm
