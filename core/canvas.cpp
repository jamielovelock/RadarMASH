// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "canvas.h"
#include "font.h"
#include "font5x7.h"
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

namespace rm {



// Float to int, limited to [lo, hi]. Anything not a number becomes lo. Keeps wild coordinates (bad data) from
// overflowing an int or turning a short loop into billions of iterations.
static inline int clampInt(float v, int lo, int hi) { return !(v > lo) ? lo : v > hi ? hi : (int)v; }
static inline bool finite4(float a, float b, float c, float d) { return isfinite(a) && isfinite(b) && isfinite(c) && isfinite(d); }

// ---- cells ----
uint32_t mixFloat(uint32_t h, float v) { uint32_t u; memcpy(&u, &v, sizeof u); return mixIn(h, u); }
HOT uint32_t mixBytes(uint32_t h, const void *p, size_t n) {
  const uint8_t *b = (const uint8_t *)p;
  for (; n >= 4; n -= 4, b += 4) { uint32_t w; memcpy(&w, b, 4); h = mixIn(h, w); }
  for (; n; n--) h = mixIn(h, *b++);
  return h;
}
HOT uint32_t sliceSum(const uint16_t *strip, int sx) {
  uint32_t h = 2166136261u;
  const uint32_t *w = (const uint32_t *)(strip + sx * SLICE_W);      // SLICE_W pixels are two words
  for (int y = 0; y < CELL_H; y++, w += SCREEN_W / 2) {
    h = (h ^ w[0]) * 0x9E3779B1u; h ^= h >> 15;                      // without the shift, changes to high bits can cancel out
    h = (h ^ w[1]) * 0x9E3779B1u; h ^= h >> 15;
  }
  return h;
}
HOT int changedSpans(const uint16_t *strip, uint32_t drawn, uint32_t *sums, bool all, Span *out) {
  int n = 0, last = -1;                                              // last: the latest changed slice, if a span may still grow from it
  for (int cx = 0; cx < CELLS_X; cx++) {
    if (!(drawn >> cx & 1)) { last = -1; continue; }                 // rubbish in the strip here: a span may not cross it
    for (int sx = cx * SLICES_PER_CELL; sx < (cx + 1) * SLICES_PER_CELL; sx++) {
      const uint32_t h = sliceSum(strip, sx);
      if (!all && h == sums[sx]) continue;
      sums[sx] = h;
      if (last < 0 || sx - last > SPAN_GAP + 1) out[n++].x0 = (int16_t)(sx * SLICE_W);
      out[n - 1].x1 = (int16_t)((sx + 1) * SLICE_W - 1);
      last = sx;
    }
  }
  return n;
}
static uint32_t shape(uint32_t kind, Color c, int alpha, float a, float b, float d, float e = 0, float f = 0, float g = 0) {
  uint32_t h = mixIn(mixIn(kind, c), (uint32_t)alpha);
  return mixFloat(mixFloat(mixFloat(mixFloat(mixFloat(mixFloat(h, a), b), d), e), f), g);
}

void CellPlan::begin() { memset(now, 0, sizeof now); }

HOT void CellPlan::touch(int x0, int y0, int x1, int y1, uint32_t h) {
  if (x1 < 0 || y1 < 0 || x0 >= SCREEN_W || y0 >= SCREEN_H) return;
  const int cx0 = x0 < 0 ? 0 : x0 / CELL_W, cx1 = x1 >= SCREEN_W ? CELLS_X - 1 : x1 / CELL_W;
  const int cy0 = y0 < 0 ? 0 : y0 / CELL_H, cy1 = y1 >= SCREEN_H ? CELLS_Y - 1 : y1 / CELL_H;
  for (int cy = cy0; cy <= cy1; cy++)
    for (int cx = cx0; cx <= cx1; cx++) now[cy][cx] = mixIn(now[cy][cx], h);
}

void CellPlan::finish() {
  for (int cy = 0; cy < CELLS_Y; cy++) {
    dirty[cy] = 0;
    for (int cx = 0; cx < CELLS_X; cx++) if (all || now[cy][cx] != last[cy][cx]) dirty[cy] |= 1u << cx;
  }
  memcpy(last, now, sizeof last);
  all = false;
}

HOT bool CellPlan::hits(int x0, int y0, int x1, int y1) const {
  if (x1 < 0 || y1 < 0 || x0 >= SCREEN_W || y0 >= SCREEN_H || y1 < y0 || x1 < x0) return false;
  const int cx0 = x0 < 0 ? 0 : x0 / CELL_W, cx1 = x1 >= SCREEN_W ? CELLS_X - 1 : x1 / CELL_W;
  const int cy0 = y0 < 0 ? 0 : y0 / CELL_H, cy1 = y1 >= SCREEN_H ? CELLS_Y - 1 : y1 / CELL_H;
  const uint32_t across = (2u << cx1) - (1u << cx0);
  for (int cy = cy0; cy <= cy1; cy++) if (dirty[cy] & across) return true;
  return false;
}

// ---- shapes ----
void Canvas::pixel(int x, int y, Color c) {
  if (record) { skip(x, y, x, y, mixIn(1, c)); return; }
  if (x < 0 || x >= SCREEN_W || !hasRow(y)) return;
  row(y)[x] = c;
}


void Canvas::fill(Color c) {
  if (skip(0, y0, SCREEN_W - 1, y0 + rows - 1, mixIn(3, c))) return;
  for (int i = 0; i < SCREEN_W * rows; i++) px[i] = c;
}

void Canvas::rect(int x, int y, int w, int h, Color c) { blendRect(x, y, w, h, c, 255); }

HOT void Canvas::blendRect(int x, int y, int w, int h, Color c, int alpha) {
  long long xe = (long long)x + w, ye = (long long)y + h;        // 64-bit: x + w may not fit in an int
  int x1 = x < 0 ? 0 : x, x2 = xe > SCREEN_W ? SCREEN_W : (int)xe;
  int y1 = y < y0 ? y0 : y, y2 = ye > y0 + rows ? y0 + rows : (int)ye;
  if (x1 >= x2 || y1 >= y2 || skip(x1, y1, x2 - 1, y2 - 1, record ? shape(4, c, alpha, x1, y1, x2, y2) : 0)) return;
  for (int yy = y1; yy < y2; yy++) {
    uint16_t *r = row(yy);
    if (alpha >= 255) for (int xx = x1; xx < x2; xx++) r[xx] = c;
    else for (int xx = x1; xx < x2; xx++) r[xx] = mix(r[xx], c, alpha);
  }
}

// Xiaolin Wu style: walk the major axis and split coverage between the two nearest pixels on the minor axis.
HOT void Canvas::line(float xa, float ya, float xb, float yb, Color c, int alpha) {
  if (!finite4(xa, ya, xb, yb)) return;
  float lo = ya < yb ? ya : yb, hi = ya < yb ? yb : ya;
  // Wholly outside this band. The margin covers the half pixel the ends are rounded out by, plus the second row
  // each step blends into.
  if (hi < y0 - 2 || lo > y0 + rows + 1) return;
  if (record || plan) {
    const uint32_t h = record ? shape(5, c, alpha, xa, ya, xb, yb) : 0;
    const float dx = xb - xa, dy = yb - ya, len = fmaxf(fabsf(dx), fabsf(dy));
    // A long line is noted piece by piece, or a slanting one would claim the whole rectangle it crosses.
    const int n = len < CELL_W ? 1 : len > 2 * SCREEN_W ? 0 : (int)(len / CELL_W) + 1;
    const float inv_n = n ? 1.0f / (float)n : 0.0f;
    const float sx = dx * inv_n, sy = dy * inv_n;
    bool nothing = true;
    float px0 = xa, py0 = ya;
    for (int i = 0; i < n || (n == 0 && i == 0); i++) {
      const float px1 = (i + 1 >= n) ? xb : (px0 + sx);
      const float py1 = (i + 1 >= n) ? yb : (py0 + sy);
      if (!skip(clampInt(fminf(px0, px1) - 2, -9, SCREEN_W + 9), clampInt(fminf(py0, py1) - 2, -9, SCREEN_H + 9),
                clampInt(fmaxf(px0, px1) + 3, -9, SCREEN_W + 9), clampInt(fmaxf(py0, py1) + 3, -9, SCREEN_H + 9), h)) { nothing = false; break; }
      px0 = px1; py0 = py1;
    }
    if (nothing) return;
  }
  bool steep = fabsf(yb - ya) > fabsf(xb - xa);
  if (steep) { float t = xa; xa = ya; ya = t; t = xb; xb = yb; yb = t; }
  if (xa > xb) { float t = xa; xa = xb; xb = t; t = ya; ya = yb; yb = t; }
  float dx = xb - xa, grad = dx < 1e-6f ? 0 : (yb - ya) / dx;
  // only the part of the major axis that can be on screen (both axes are 360 long)
  int xs = clampInt(floorf(xa + 0.5f), -1, SCREEN_W), xe = clampInt(floorf(xb + 0.5f), -1, SCREEN_W);
  float y = ya + grad * (xs - xa);
  // the same pixels as blend() would give, written straight into this strip's rows
  auto put = [c](uint16_t *p, int a) { if (a > 0) *p = a >= 255 ? c : mix(*p, c, a); };
  const int top = y0, end = y0 + rows;
  for (int x = xs; x <= xe; x++, y += grad) {
    if (!(y > -2.0f && y < SCREEN_W + 1.0f)) continue;
    int yi = y >= 0.0f ? (int)y : (int)floorf(y);
    if (steep ? x < top || x >= end : yi + 1 < top || yi >= end) continue;
    int a = (int)((y - yi) * 255);
    int a0 = div255((255 - a) * alpha), a1 = div255(a * alpha);
    if (steep) {
      uint16_t *r = row(x);
      if (yi >= 0 && yi < SCREEN_W) put(r + yi, a0);
      if (yi + 1 >= 0 && yi + 1 < SCREEN_W) put(r + yi + 1, a1);
    } else if (x >= 0 && x < SCREEN_W) {
      if (yi >= top) put(row(yi) + x, a0);
      if (yi + 1 < end) put(row(yi + 1) + x, a1);
    }
  }
}

void Canvas::ring(float cx, float cy, float r, Color c) {
  if (!finite4(cx, cy, r, 0)) return;
  if (skip(clampInt(cx - r - 2, -9, SCREEN_W + 9), clampInt(cy - r - 2, -9, SCREEN_H + 9), clampInt(cx + r + 3, -9, SCREEN_W + 9), clampInt(cy + r + 3, -9, SCREEN_H + 9),
           record ? shape(6, c, 255, cx, cy, r) : 0)) return;
  const float r_in = r > 1.0f ? r - 1.0f : 0.0f, r_in2 = r_in * r_in, r_out2 = (r + 1.0f) * (r + 1.0f);
  int ya = clampInt(floorf(cy - r - 1), y0, y0 + rows), yb = clampInt(ceilf(cy + r + 1), y0 - 1, y0 + rows - 1);
  for (int y = ya; y <= yb; y++) {
    const float dy = y - cy, dy2 = dy * dy, h2 = r_out2 - dy2;
    if (h2 < 0) continue;
    const float half = sqrtf(h2);
    const int xa = clampInt(floorf(cx - half), 0, SCREEN_W), xb = clampInt(ceilf(cx + half), -1, SCREEN_W - 1);
    uint16_t *out = row(y);
    for (int x = xa; x <= xb; x++) {
      const float d2 = (x - cx) * (x - cx) + dy2;
      if (d2 < r_in2 || d2 > r_out2) continue;
      const float d = fabsf(sqrtf(d2) - r);
      if (d < 1.0f) {
        const int a = (int)((1.0f - d) * 255);
        if (a > 0) out[x] = a >= 255 ? c : mix(out[x], c, a);
      }
    }
  }
}

HOT void Canvas::disc(float cx, float cy, float r, Color c) {
  if (!finite4(cx, cy, r, 0)) return;
  if (skip(clampInt(cx - r - 2, -9, SCREEN_W + 9), clampInt(cy - r - 2, -9, SCREEN_H + 9), clampInt(cx + r + 3, -9, SCREEN_W + 9), clampInt(cy + r + 3, -9, SCREEN_H + 9),
           record ? shape(7, c, 255, cx, cy, r) : 0)) return;
  const int ya = clampInt(floorf(cy - r - 1), y0, y0 + rows), yb = clampInt(ceilf(cy + r + 1), y0 - 1, y0 + rows - 1);
  const int xa = clampInt(floorf(cx - r - 1), 0, SCREEN_W), xb = clampInt(ceilf(cx + r + 1), -1, SCREEN_W - 1);
  const float r_max = r + 0.5f, r_max2 = r_max * r_max;
  for (int y = ya; y <= yb; y++) {
    const float dy = y - cy, dy2 = dy * dy;
    uint16_t *out = row(y);
    for (int x = xa; x <= xb; x++) {
      const float d2 = (x - cx) * (x - cx) + dy2;
      if (d2 >= r_max2) continue;
      const float d = r_max - sqrtf(d2);
      if (d >= 1.0f) out[x] = c;
      else {
        const int a = (int)(d * 255);
        if (a > 0) out[x] = mix(out[x], c, a);
      }
    }
  }
}

void Canvas::triangle(float ax, float ay, float bx, float by, float cx, float cy, Color c) {
  float minx = fminf(ax, fminf(bx, cx)), maxx = fmaxf(ax, fmaxf(bx, cx));
  float miny = fminf(ay, fminf(by, cy)), maxy = fmaxf(ay, fmaxf(by, cy));
  if (!finite4(minx, maxx, miny, maxy)) return;
  if (skip(clampInt(minx - 1, -9, SCREEN_W + 9), clampInt(miny - 1, -9, SCREEN_H + 9), clampInt(maxx + 2, -9, SCREEN_W + 9), clampInt(maxy + 2, -9, SCREEN_H + 9),
           record ? shape(8, c, 255, ax, ay, bx, by, cx, cy) : 0)) return;
  int ya = clampInt(floorf(miny), y0, y0 + rows), yb = clampInt(ceilf(maxy), y0 - 1, y0 + rows - 1);
  int xa = clampInt(floorf(minx), 0, SCREEN_W), xb = clampInt(ceilf(maxx), -1, SCREEN_W - 1);
  float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
  if (fabsf(area) < 1e-6f) return;
  float s = area < 0 ? -1.0f : 1.0f;
  // 2x2 supersampling gives soft edges on what are very small shapes
  static const float off[2] = {0.25f, 0.75f};
  for (int y = ya; y <= yb; y++)
    for (int x = xa; x <= xb; x++) {
      int hit = 0;
      for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
          float qx = x + off[i] - 0.5f, qy = y + off[j] - 0.5f;
          float w0 = s * ((bx - ax) * (qy - ay) - (by - ay) * (qx - ax));
          float w1 = s * ((cx - bx) * (qy - by) - (cy - by) * (qx - bx));
          float w2 = s * ((ax - cx) * (qy - cy) - (ay - cy) * (qx - cx));
          if (w0 >= 0 && w1 >= 0 && w2 >= 0) hit++;
        }
      if (hit) blend(x, y, c, hit * 255 / 4);
    }
}

// ---- fonts ----
static int active_font = 0;

int fontIndex(const char *id) {
  for (int i = 0; i < FONT_COUNT; i++) if (strcmp(FONTS[i].id, id) == 0) return i;
  return -1;
}
void setFont(int index) { active_font = index >= 0 && index < FONT_COUNT ? index : 0; }
int currentFont() { return active_font; }

static inline int tier(int size) { return size < 1 ? 0 : size > 3 ? 2 : size - 1; }
static inline const FontFace *faceFor(int size) { return FONTS[active_font].face[tier(size)]; }
// Which of a face's 96 glyphs draws this byte: ASCII, the degree sign (0xF8), or a question mark for anything else.
static inline const Glyph &glyphFor(const FontFace *f, unsigned char ch) {
  return f->glyphs[ch >= 32 && ch <= 126 ? ch - 32 : ch == 0xF8 ? 95 : '?' - 32];
}

int lineHeight(int size) {
  const FontFace *f = faceFor(size);
  return f ? f->height : 8 * (size < 1 ? 1 : size);
}

size_t fontsJson(char *out, size_t n) {
  size_t used = 0;
  for (int i = 0; i < FONT_COUNT; i++) {
    int w = snprintf(out + used, n - used, "%s{\"id\":\"%s\",\"name\":\"%s\"}", i ? "," : "[", FONTS[i].id, FONTS[i].name);
    if (w < 0 || (size_t)w >= n - used) { if (n) out[0] = 0; return 0; }
    used += (size_t)w;
  }
  if (used + 2 > n) { if (n) out[0] = 0; return 0; }
  out[used++] = ']'; out[used] = 0;
  return used;
}

int Canvas::textWidth(const char *s, int size) {
  const FontFace *f = faceFor(size);
  if (!f) return *s ? (int)strlen(s) * 6 * size - size : 0;
  int w = 0;
  for (; *s; s++) w += glyphFor(f, (unsigned char)*s).advance;
  return w;
}

// A typeface glyph: each pixel carries how much of it the letter covers, blended over what is already there. The
// colour's share at each of the 15 levels is worked out once a string (pre), and the glyph is clipped once, not per pixel.
struct GlyphInk { Color c; int r[16], g[16], b[16]; };
HOT static void drawGlyph(Canvas &c, const FontFace *f, const Glyph &g, int x, int y, const GlyphInk &ink) {
  const int stride = (g.w + 1) / 2, gx = x + g.left;
  const int r0 = c.y0 > y ? c.y0 - y : 0, r1 = c.y0 + c.rows - y < f->height ? c.y0 + c.rows - y : f->height;
  const int i0 = gx < 0 ? -gx : 0, i1 = SCREEN_W - gx < g.w ? SCREEN_W - gx : g.w;
  for (int row = r0; row < r1; row++) {
    const uint8_t *bits = f->data + g.offset + row * stride;
    uint16_t *out = c.row(y + row) + gx;
    for (int i = i0; i < i1; i++) {
      const int a = (i & 1) ? bits[i >> 1] & 15 : bits[i >> 1] >> 4;
      if (!a) continue;
      if (a == 15) { out[i] = ink.c; continue; }
      const Color d = out[i];
      const int ia = 255 - a * 17;
      out[i] = (Color)((div255((d >> 11) * ia + ink.r[a]) << 11) | (div255(((d >> 5) & 63) * ia + ink.g[a]) << 5) |
                       div255((d & 31) * ia + ink.b[a]));
    }
  }
}

// The same glyphs decoded once into runs, so drawing skips blank pixels and the 4-bit unpacking. Per row: count, start,
// then a byte a pixel (zeros only in short gaps); a count of 0 ends the row. Built per face on first use.
int glyph_mode = 2;                                                // 0 packed bitmaps, 1 runs, 2 runs with the 5-bit blend
void *(*glyph_alloc)(size_t) = malloc;
struct FaceRuns { const FontFace *f; uint32_t *row_at; uint8_t *data; };
static FaceRuns face_runs[9];

static const FaceRuns *runsFor(const FontFace *f) {
  for (FaceRuns &r : face_runs) if (r.f == f) return r.data ? &r : nullptr;
  FaceRuns *r = nullptr;
  for (FaceRuns &e : face_runs) if (!e.f) { r = &e; break; }
  if (!r) return nullptr;
  r->f = f;                                                        // set even on failure: never tried twice
  const int h = f->height;
  for (int pass = 0; pass < 2; pass++) {
    size_t at = 0;
    for (int gi = 0; gi < 96; gi++) {
      const Glyph &g = f->glyphs[gi];
      const int stride = (g.w + 1) / 2;
      for (int row = 0; row < h; row++) {
        const uint8_t *bits = f->data + g.offset + row * stride;
        auto px = [&](int i) { return (i & 1) ? bits[i >> 1] & 15 : bits[i >> 1] >> 4; };
        if (pass) r->row_at[gi * h + row] = (uint32_t)at;
        for (int i = 0; i < g.w;) {
          if (!px(i)) { i++; continue; }
          int end = i + 1;                                         // through gaps of up to three blank pixels
          for (int k = end; k < g.w && k - end < 4; k++) if (px(k)) end = k + 1;
          for (int n = end - i; n > 0;) {
            const int part = n > 255 ? 255 : n;
            if (pass) { r->data[at] = (uint8_t)part; r->data[at + 1] = (uint8_t)i; for (int k = 0; k < part; k++) r->data[at + 2 + k] = (uint8_t)px(i + k); }
            at += 2 + part; i += part; n -= part;
          }
        }
        if (pass) r->data[at] = 0;
        at++;
      }
    }
    if (!pass) {
      r->row_at = (uint32_t *)glyph_alloc(sizeof(uint32_t) * 96 * h);
      r->data = (uint8_t *)glyph_alloc(at);
      if (!r->row_at || !r->data) { r->data = nullptr; return nullptr; }   // may keep half, once a face at most
    }
  }
  return r;
}

HOT static void drawGlyphRuns(Canvas &c, const FaceRuns &fr, int gi, int x, int y, const GlyphInk &ink) {
  const int h = fr.f->height;
  const int r0 = c.y0 > y ? c.y0 - y : 0, r1 = c.y0 + c.rows - y < h ? c.y0 + c.rows - y : h;
  for (int row = r0; row < r1; row++) {
    const uint8_t *p = fr.data + fr.row_at[gi * h + row];
    uint16_t *line = c.row(y + row) + x;
    for (int n; (n = *p) != 0; p += 2 + n) {
      uint16_t *out = line + p[1];
      const uint8_t *al = p + 2;
      for (int i = 0; i < n; i++) {
        const int a = al[i];
        if (!a) continue;
        if (a == 15) { out[i] = ink.c; continue; }
        const Color d = out[i];
        const int ia = 255 - a * 17;
        out[i] = (Color)((div255((d >> 11) * ia + ink.r[a]) << 11) | (div255(((d >> 5) & 63) * ia + ink.g[a]) << 5) |
                         div255((d & 31) * ia + ink.b[a]));
      }
    }
  }
}

// As above with the colour spread into one word (green high, red and blue low) and a 5-bit share: one multiply a pixel.
// Shades may differ by a step from the exact blend.
static const uint8_t A32[16] = {0, 2, 4, 6, 9, 11, 13, 15, 17, 19, 21, 23, 26, 28, 30, 32};
HOT static void drawGlyphRuns5(Canvas &c, const FaceRuns &fr, int gi, int x, int y, Color col, const uint32_t *ink) {
  const int h = fr.f->height;
  const int r0 = c.y0 > y ? c.y0 - y : 0, r1 = c.y0 + c.rows - y < h ? c.y0 + c.rows - y : h;
  for (int row = r0; row < r1; row++) {
    const uint8_t *p = fr.data + fr.row_at[gi * h + row];
    uint16_t *line = c.row(y + row) + x;
    for (int n; (n = *p) != 0; p += 2 + n) {
      uint16_t *out = line + p[1];
      const uint8_t *al = p + 2;
      for (int i = 0; i < n; i++) {
        const int a = al[i];
        if (!a) continue;
        if (a == 15) { out[i] = col; continue; }
        const uint32_t d = out[i], bg = (d | d << 16) & 0x07E0F81Fu;
        const uint32_t v = ((ink[a] + bg * (32 - A32[a])) >> 5) & 0x07E0F81Fu;
        out[i] = (Color)(v | v >> 16);
      }
    }
  }
}

static uint32_t textSum(int x, int y, const char *s, int scale, Color c) {
  uint32_t h = mixIn(mixIn(mixIn(mixIn(9, c), (uint32_t)x), (uint32_t)y), (uint32_t)(scale * 256 + active_font));
  return mixBytes(h, s, strlen(s));
}

HOT void Canvas::text(int x, int y, const char *s, int scale, Color c) {
  if (scale < 1) return;
  if (const FontFace *f = faceFor(scale)) {
    if (y + f->height <= y0 || y >= y0 + rows) return;
    if (record || plan) {
      int left = x, right = x, pen = x;                            // a letter may lean out past its own width
      for (const char *p = s; *p; p++) {
        const Glyph &g = glyphFor(f, (unsigned char)*p);
        if (pen + g.left < left) left = pen + g.left;
        if (pen + g.left + g.w > right) right = pen + g.left + g.w;
        pen += g.advance;
      }
      if (skip(left, y, right, y + f->height - 1, record ? textSum(x, y, s, scale, c) : 0)) return;
    }
    const FaceRuns *fr = glyph_mode ? runsFor(f) : nullptr;
    const bool five = fr && glyph_mode == 2;
    GlyphInk ink;
    bool ink_ready = false;
    auto ensureInk = [&]() {
      if (ink_ready) return;
      ink_ready = true;
      ink.c = c;
      for (int a = 1; a < 15; a++) ink.r[a] = (c >> 11) * a * 17 + 127, ink.g[a] = ((c >> 5) & 63) * a * 17 + 127, ink.b[a] = (c & 31) * a * 17 + 127;
    };
    uint32_t ink5[16];
    if (five) { const uint32_t fg = (c | (uint32_t)c << 16) & 0x07E0F81Fu; for (int a = 1; a < 15; a++) ink5[a] = fg * A32[a] + 0x02008010u; }   // rounding half a step in each
    const int top = y < y0 ? y0 : y, bottom = y + f->height > y0 + rows ? y0 + rows - 1 : y + f->height - 1;
    for (; *s; s++) {
      const Glyph &g = glyphFor(f, (unsigned char)*s);
      const int gx = x + g.left;
      if (g.w && gx + g.w > 0 && gx < SCREEN_W && !(plan && !plan->hits(gx, top, gx + g.w - 1, bottom))) {
        if (fr && gx >= 0 && gx + g.w <= SCREEN_W) {               // runs for a whole letter; one the screen edge cuts the old way
          if (five) drawGlyphRuns5(*this, *fr, (int)(&g - f->glyphs), gx, y, c, ink5);
          else { ensureInk(); drawGlyphRuns(*this, *fr, (int)(&g - f->glyphs), gx, y, ink); }
        } else { ensureInk(); drawGlyph(*this, f, g, x, y, ink); }
      }
      x += g.advance;
    }
    return;
  }
  if (y + 8 * scale <= y0 || y >= y0 + rows) return;
  if ((record || plan) && skip(x, y, x + 6 * scale * (int)strlen(s), y + 8 * scale - 1, record ? textSum(x, y, s, scale, c) : 0)) return;
  // The classic pixel font: work out once which of the glyph's eight rows fall in this strip, then write pixels
  // straight into the buffer.
  for (; *s; s++, x += 6 * scale) {
    if (x + 5 * scale <= 0 || x >= SCREEN_W) continue;
    const uint8_t *g = FONT5X7 + (uint8_t)*s * 5;
    for (int bit = 0; bit < 8; bit++) {
      uint8_t mask = (uint8_t)(1 << bit);
      if (!((g[0] | g[1] | g[2] | g[3] | g[4]) & mask)) continue;
      for (int sy = 0; sy < scale; sy++) {
        int py = y + bit * scale + sy;
        if (!hasRow(py)) continue;
        uint16_t *r = row(py);
        for (int col = 0; col < 5; col++) {
          if (!(g[col] & mask)) continue;
          int px = x + col * scale;
          for (int sx = 0; sx < scale; sx++, px++)
            if (px >= 0 && px < SCREEN_W) r[px] = c;
        }
      }
    }
  }
}

void Canvas::textCentred(int cx, int y, const char *s, int scale, Color c) { text(cx - textWidth(s, scale) / 2, y, s, scale, c); }

static inline int scaledTierFor(int target_h) {
  return target_h <= 12 ? 1 : target_h <= 19 ? 2 : 3;
}
static inline int scaleRound(int v, int num, int den) {
  return v >= 0 ? (v * num + den / 2) / den : -((-v) * num + den / 2) / den;
}
static inline int scaledMetric(int v, int target_h, int base_h) {
  if (v == 0) return 0;
  int out = scaleRound(v, target_h, base_h);
  return out == 0 ? (v > 0 ? 1 : -1) : out;
}
static inline int classicCellW(int target_h) { int w = (5 * target_h + 4) / 8; return w < 1 ? 1 : w; }
static inline int classicGap(int target_h) { int g = (target_h + 4) / 8; return g < 1 ? 1 : g; }

static uint32_t textScaledSum(int x, int y, const char *s, int target_h, Color c) {
  uint32_t h = mixIn(mixIn(mixIn(mixIn(10, c), (uint32_t)x), (uint32_t)y), (uint32_t)(target_h * 256 + active_font));
  return mixBytes(h, s, strlen(s));
}

int Canvas::textScaledWidth(const char *s, int target_h) {
  if (!s || !*s) return 0;
  if (target_h < 1) target_h = 1;
  if (target_h > 96) target_h = 96;
  const int base = scaledTierFor(target_h);
  const FontFace *f = faceFor(base);
  if (!f) {
    const int base_h = 8 * base;
    if (target_h == base_h) return textWidth(s, base);
    const int cw = classicCellW(target_h), gap = classicGap(target_h);
    return (int)strlen(s) * (cw + gap) - gap;
  }
  if (target_h == f->height) return textWidth(s, base);
  int w = 0;
  for (; *s; s++) w += scaledMetric(glyphFor(f, (unsigned char)*s).advance, target_h, f->height);
  return w;
}

static inline int sampleGlyph4(const FontFace *f, const Glyph &g, int sx, int sy) {
  if (sx < 0) sx = 0; else if (sx >= g.w) sx = g.w - 1;
  if (sy < 0) sy = 0; else if (sy >= f->height) sy = f->height - 1;
  const int stride = (g.w + 1) / 2;
  const uint8_t b = f->data[g.offset + sy * stride + (sx >> 1)];
  return (sx & 1) ? (b & 15) : (b >> 4);
}

void Canvas::textScaled(int x, int y, const char *s, int target_h, Color c) {
  if (!s || !*s) return;
  if (target_h < 1) target_h = 1;
  if (target_h > 96) target_h = 96;
  const int base = scaledTierFor(target_h);
  const FontFace *f = faceFor(base);
  if (f) {
    const int base_h = f->height;
    if (target_h == base_h) { text(x, y, s, base, c); return; }
    if (y + target_h <= y0 || y >= y0 + rows) return;
    if (record || plan) {
      int left = x, right = x, pen = x;
      for (const char *p = s; *p; p++) {
        const Glyph &g = glyphFor(f, (unsigned char)*p);
        const int gl = scaledMetric(g.left, target_h, base_h);
        const int gw = g.w ? (scaleRound(g.w, target_h, base_h) < 1 ? 1 : scaleRound(g.w, target_h, base_h)) : 0;
        if (pen + gl < left) left = pen + gl;
        if (pen + gl + gw > right) right = pen + gl + gw;
        pen += scaledMetric(g.advance, target_h, base_h);
      }
      if (skip(left, y, right, y + target_h - 1, record ? textScaledSum(x, y, s, target_h, c) : 0)) return;
    }
    const int r0 = y < y0 ? y0 - y : 0;
    const int r1 = y + target_h > y0 + rows ? y0 + rows - y : target_h;
    int pen = x;
    for (; *s; s++) {
      const Glyph &g = glyphFor(f, (unsigned char)*s);
      const int gw = g.w ? (scaleRound(g.w, target_h, base_h) < 1 ? 1 : scaleRound(g.w, target_h, base_h)) : 0;
      const int gx = pen + scaledMetric(g.left, target_h, base_h);
      pen += scaledMetric(g.advance, target_h, base_h);
      if (!g.w || !gw || gx + gw <= 0 || gx >= SCREEN_W) continue;
      const int d0 = gx < 0 ? -gx : 0;
      const int d1 = gx + gw > SCREEN_W ? SCREEN_W - gx : gw;
      const int sy_step = (base_h << 8) / target_h;
      const int sx_step = (g.w << 8) / gw;
      int sy_fp = sy_step / 2 - 128;
      sy_fp += r0 * sy_step;
      for (int dy = r0; dy < r1; dy++, sy_fp += sy_step) {
        int iy0 = sy_fp < 0 ? 0 : sy_fp >> 8;
        int fy = sy_fp < 0 ? 0 : sy_fp & 255;
        if (iy0 >= base_h - 1) { iy0 = base_h - 1; fy = 0; }
        const int iy1 = fy ? iy0 + 1 : iy0;
        const uint32_t wy0 = (uint32_t)(256 - fy), wy1 = (uint32_t)fy;
        uint16_t *out = row(y + dy) + gx;
        int sx_fp = sx_step / 2 - 128 + d0 * sx_step;
        for (int dx = d0; dx < d1; dx++, sx_fp += sx_step) {
          int ix0 = sx_fp < 0 ? 0 : sx_fp >> 8;
          int fx = sx_fp < 0 ? 0 : sx_fp & 255;
          if (ix0 >= g.w - 1) { ix0 = g.w - 1; fx = 0; }
          const int ix1 = fx ? ix0 + 1 : ix0;
          const int a00 = sampleGlyph4(f, g, ix0, iy0);
          const int a10 = fx ? sampleGlyph4(f, g, ix1, iy0) : a00;
          const int a01 = fy ? sampleGlyph4(f, g, ix0, iy1) : a00;
          const int a11 = (fx && fy) ? sampleGlyph4(f, g, ix1, iy1) : (fx ? a10 : a01);
          const uint32_t top = (uint32_t)(a00 * (256 - fx) + a10 * fx);
          const uint32_t bot = (uint32_t)(a01 * (256 - fx) + a11 * fx);
          const int alpha = (int)(((top * wy0 + bot * wy1) * 17u) >> 16);
          if (alpha <= 0) continue;
          out[dx] = alpha >= 255 ? c : mix(out[dx], c, alpha);
        }
      }
    }
    return;
  }
  const int base_h = 8 * base;
  if (target_h == base_h) { text(x, y, s, base, c); return; }
  if (y + target_h <= y0 || y >= y0 + rows) return;
  const int cw = classicCellW(target_h), gap = classicGap(target_h), step = cw + gap;
  const int total_w = (int)strlen(s) * step - gap;
  if ((record || plan) && skip(x, y, x + total_w, y + target_h - 1, record ? textScaledSum(x, y, s, target_h, c) : 0)) return;
  const int r0 = y < y0 ? y0 - y : 0;
  const int r1 = y + target_h > y0 + rows ? y0 + rows - y : target_h;
  for (; *s; s++, x += step) {
    if (x + cw <= 0 || x >= SCREEN_W) continue;
    const uint8_t *g = FONT5X7 + (uint8_t)*s * 5;
    for (int dy = r0; dy < r1; dy++) {
      const int bit = (dy * 8) / target_h;
      const uint8_t mask = (uint8_t)(1 << bit);
      if (!((g[0] | g[1] | g[2] | g[3] | g[4]) & mask)) continue;
      uint16_t *r = row(y + dy);
      for (int dx = 0; dx < cw; dx++) {
        const int px = x + dx;
        if (px < 0 || px >= SCREEN_W) continue;
        if (g[(dx * 5) / cw] & mask) r[px] = c;
      }
    }
  }
}

void Canvas::textScaledCentred(int cx, int y, const char *s, int target_h, Color c) {
  textScaled(cx - textScaledWidth(s, target_h) / 2, y, s, target_h, c);
}

bool rasterizeTextScaledAlpha(const char *s, int target_h, uint8_t *out, int max_w, int max_h,
                              int &ox, int &oy, int &w, int &h, int pad) {
  if (!s || !*s || !out || max_w <= 0 || max_h <= 0) return false;
  if (target_h < 1) target_h = 1;
  if (target_h > 96) target_h = 96;
  if (pad < 0) pad = 0;
  const int base = scaledTierFor(target_h);
  const FontFace *f = faceFor(base);
  if (f) {
    const int base_h = f->height;
    const bool native = (target_h == base_h);
    int left = 0, right = 0, pen = 0;
    for (const char *p = s; *p; p++) {
      const Glyph &g = glyphFor(f, (unsigned char)*p);
      const int gl = native ? g.left : scaledMetric(g.left, target_h, base_h);
      const int gw = native ? g.w : (g.w ? (scaleRound(g.w, target_h, base_h) < 1 ? 1 : scaleRound(g.w, target_h, base_h)) : 0);
      if (pen + gl < left) left = pen + gl;
      if (pen + gl + gw > right) right = pen + gl + gw;
      pen += native ? g.advance : scaledMetric(g.advance, target_h, base_h);
    }
    w = (right - left) + 2 * pad;
    h = target_h + 2 * pad;
    ox = left - pad;
    oy = -pad;
    if (w <= 0 || h <= 0 || w > max_w || h > max_h) return false;
    memset(out, 0, (size_t)w * (size_t)h);
    pen = 0;
    for (; *s; s++) {
      const Glyph &g = glyphFor(f, (unsigned char)*s);
      if (native) {
        const int gx = pen + g.left - left + pad;
        pen += g.advance;
        if (!g.w) continue;
        for (int dy = 0; dy < base_h; dy++) {
          uint8_t *dst = out + (dy + pad) * w + gx;
          for (int dx = 0; dx < g.w; dx++) {
            const uint8_t a = (uint8_t)(sampleGlyph4(f, g, dx, dy) * 17);
            if (a > dst[dx]) dst[dx] = a;
          }
        }
      } else {
        const int gw = g.w ? (scaleRound(g.w, target_h, base_h) < 1 ? 1 : scaleRound(g.w, target_h, base_h)) : 0;
        const int gx = pen + scaledMetric(g.left, target_h, base_h) - left + pad;
        pen += scaledMetric(g.advance, target_h, base_h);
        if (!g.w || !gw) continue;
        const int sy_step = (base_h << 8) / target_h;
        const int sx_step = (g.w << 8) / gw;
        int sy_fp = sy_step / 2 - 128;
        for (int dy = 0; dy < target_h; dy++, sy_fp += sy_step) {
          int iy0 = sy_fp < 0 ? 0 : sy_fp >> 8;
          int fy = sy_fp < 0 ? 0 : sy_fp & 255;
          if (iy0 >= base_h - 1) { iy0 = base_h - 1; fy = 0; }
          const int iy1 = fy ? iy0 + 1 : iy0;
          const uint32_t wy0 = (uint32_t)(256 - fy), wy1 = (uint32_t)fy;
          uint8_t *dst = out + (dy + pad) * w + gx;
          int sx_fp = sx_step / 2 - 128;
          for (int dx = 0; dx < gw; dx++, sx_fp += sx_step) {
            int ix0 = sx_fp < 0 ? 0 : sx_fp >> 8;
            int fx = sx_fp < 0 ? 0 : sx_fp & 255;
            if (ix0 >= g.w - 1) { ix0 = g.w - 1; fx = 0; }
            const int ix1 = fx ? ix0 + 1 : ix0;
            const int a00 = sampleGlyph4(f, g, ix0, iy0);
            const int a10 = fx ? sampleGlyph4(f, g, ix1, iy0) : a00;
            const int a01 = fy ? sampleGlyph4(f, g, ix0, iy1) : a00;
            const int a11 = (fx && fy) ? sampleGlyph4(f, g, ix1, iy1) : (fx ? a10 : a01);
            const uint32_t top = (uint32_t)(a00 * (256 - fx) + a10 * fx);
            const uint32_t bot = (uint32_t)(a01 * (256 - fx) + a11 * fx);
            const uint8_t alpha = (uint8_t)(((top * wy0 + bot * wy1) * 17u) >> 16);
            if (alpha > dst[dx]) dst[dx] = alpha;
          }
        }
      }
    }
    return true;
  }
  const int base_h = 8 * base;
  const bool native = (target_h == base_h);
  const int cw = native ? 5 * base : classicCellW(target_h);
  const int gap = native ? base : classicGap(target_h);
  const int step = cw + gap;
  int total_w = (int)strlen(s) * step - gap;
  if (total_w < 0) total_w = 0;
  w = total_w + 2 * pad;
  h = target_h + 2 * pad;
  ox = -pad;
  oy = -pad;
  if (w <= 0 || h <= 0 || w > max_w || h > max_h) return false;
  memset(out, 0, (size_t)w * (size_t)h);
  int x = pad;
  for (; *s; s++, x += step) {
    const uint8_t *g = FONT5X7 + (uint8_t)*s * 5;
    if (native) {
      for (int bit = 0; bit < 8; bit++) {
        const uint8_t mask = (uint8_t)(1 << bit);
        if (!((g[0] | g[1] | g[2] | g[3] | g[4]) & mask)) continue;
        for (int sy = 0; sy < base; sy++) {
          uint8_t *dst = out + (bit * base + sy + pad) * w + x;
          for (int col = 0; col < 5; col++) {
            if (!(g[col] & mask)) continue;
            for (int sx = 0; sx < base; sx++) dst[col * base + sx] = 255;
          }
        }
      }
    } else {
      for (int dy = 0; dy < target_h; dy++) {
        const int bit = (dy * 8) / target_h;
        const uint8_t mask = (uint8_t)(1 << bit);
        if (!((g[0] | g[1] | g[2] | g[3] | g[4]) & mask)) continue;
        uint8_t *dst = out + (dy + pad) * w + x;
        for (int dx = 0; dx < cw; dx++)
          if (g[(dx * 5) / cw] & mask) dst[dx] = 255;
      }
    }
  }
  return true;
}

}  // namespace rm
