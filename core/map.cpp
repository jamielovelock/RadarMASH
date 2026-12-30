// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "map.h"
#include "radar.h"
#include <math.h>
#include <string.h>

namespace rm {

static const double PI_D = 3.14159265358979323846;

double mercatorX(double lon, int zoom) { return (lon + 180.0) / 360.0 * TILE_SIZE * (double)(1 << zoom); }

double mercatorY(double lat, int zoom) {
  if (lat > 85.0511) lat = 85.0511;                 // the square map stops here
  if (lat < -85.0511) lat = -85.0511;
  double s = sin(lat * PI_D / 180.0);
  return (0.5 - log((1.0 + s) / (1.0 - s)) / (4.0 * PI_D)) * TILE_SIZE * (double)(1 << zoom);
}

int zoomForRange(double lat, float range_km, int detail) {
  double screen_m_per_px = (double)range_km * 1000.0 / RADAR_RADIUS;
  double world_m_per_px = 156543.03392 * cos(lat * PI_D / 180.0);   // at zoom 0
  if (!(screen_m_per_px > 0) || !(world_m_per_px > 0)) return 0;
  int z = (int)lround(log2(world_m_per_px / screen_m_per_px)) + (detail < 0 ? 0 : detail > 2 ? 2 : detail);
  return z < 0 ? 0 : z > MAX_ZOOM ? MAX_ZOOM : z;
}

static inline Color restyle(Color c, MapStyle style) {
  if (style == MapStyle::AsIs) return c;
  int r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3;
  int v = 255 - (r * 30 + g * 59 + b * 11) / 100;   // inverted brightness: pale land goes dark, dark lines go bright
  v = v * v / 255 + v / 3;                          // keep the background down and let roads and text stand out
  if (v > 255) v = 255;
  return style == MapStyle::Green ? rgb(v / 6, v, v / 2) : rgb(v * 3 / 4, v * 13 / 16, v);
}

// Where a screen column (or row) falls on the map. Worked out once for each, as whole numbers: the processor has no
// hardware for doubles, and doing these sums at every pixel took most of the time a map took to build.
static void place(MapPlace &out, double g, int first_tile, double step, int shrink) {
  const int t = (int)floor(floor(g) / TILE_SIZE);
  auto clamped = [](int v) { return (uint8_t)(v < 0 ? 0 : v > TILE_SIZE - 1 ? TILE_SIZE - 1 : v); };   // at a tile's edge, repeat its edge
  out.tile = (uint8_t)(t - first_tile);
  if (shrink > 1) {
    for (int i = 0; i < shrink; i++) out.p[i] = clamped((int)floor(g + ((i + 0.5) / shrink - 0.5) * step) - t * TILE_SIZE);
    return;
  }
  const double s = g - 0.5 - (double)t * TILE_SIZE;   // in tile pixels, measured from pixel centres
  const int a = (int)floor(s);
  out.p[0] = clamped(a); out.p[1] = clamped(a + 1); out.w = (uint8_t)((s - a) * 256);
}

void planMap(MapPlan &plan, MapImage &out, double home_lat, double home_lon, float range_km, MapStyle style, int detail) {
  const int zoom = zoomForRange(home_lat, range_km, detail);
  const double km_per_px = (double)range_km / RADAR_RADIUS;
  const double km_per_deg_lon = 111.32 * cos(home_lat * PI_D / 180.0);

  // The radar is drawn on a flat grid of kilometres around home, so each screen column is one longitude and each row one
  // latitude.
  auto colAt = [&](int x) { return mercatorX(home_lon + (x - CENTRE) * km_per_px / km_per_deg_lon, zoom); };
  auto rowAt = [&](int y) { return mercatorY(home_lat + (CENTRE - y) * km_per_px / 110.57, zoom); };
  const double step = colAt(1) - colAt(0);           // tile pixels per screen pixel
  plan.zoom = zoom; plan.style = style;
  plan.shrink = step > 3.2 ? 4 : step > 2.4 ? 3 : step > 1.5 ? 2 : 1;
  plan.first_y = (int)floor(rowAt(0) / TILE_SIZE); plan.down = (int)floor(rowAt(SCREEN_H - 1) / TILE_SIZE) - plan.first_y + 1;
  plan.first_x = (int)floor(colAt(0) / TILE_SIZE); plan.across = (int)floor(colAt(SCREEN_W - 1) / TILE_SIZE) - plan.first_x + 1;
  for (int x = 0; x < SCREEN_W; x++) place(plan.cols[x], colAt(x), plan.first_x, step, plan.shrink);
  for (int y = 0; y < SCREEN_H; y++) place(plan.rows[y], rowAt(y), plan.first_y, step, plan.shrink);
  memset(out.px, 0, sizeof out.px);
  out.zoom = zoom;
}

bool MapPlan::where(int i, int &x, int &y) const {
  const int world = 1 << zoom;
  y = first_y + i / across;
  x = (((first_x + i % across) % world) + world) % world;     // across the date line
  return y >= 0 && y < world;
}

void drawMapTile(MapImage &out, const MapPlan &plan, int i, const uint16_t *t) {
  const int col_tile = i % plan.across, row_tile = i / plan.across, shrink = plan.shrink;
  const float limit = (RADAR_RADIUS + 1.5f) * (RADAR_RADIUS + 1.5f);
  int from = 0, to = SCREEN_W;                                        // the columns on this tile
  while (from < to && plan.cols[from].tile != col_tile) from++;
  while (to > from && plan.cols[to - 1].tile != col_tile) to--;
  // Tile pixels rarely line up one-to-one with screen pixels (the zoom levels are a factor of two apart), so each
  // screen pixel is a blend of the four tile pixels around it. Taking just the nearest one looks blocky.
  for (int y = 0; y < SCREEN_H; y++) {
    const MapPlace &row = plan.rows[y];
    if (row.tile != row_tile) continue;
    const float dy = y - CENTRE;
    const uint16_t *ta = t + row.p[0] * TILE_SIZE, *tb = t + row.p[1] * TILE_SIZE;
    uint16_t *to_px = out.px + y * SCREEN_W;
    for (int x = from; x < to; x++) {
      const MapPlace &col = plan.cols[x];
      const float dx = x - CENTRE;
      if (dx * dx + dy * dy > limit) continue;                        // outside the glass
      if (shrink > 1) {                                               // several tile pixels per screen pixel: average them
        int r = 0, g = 0, b = 0;
        for (int j = 0; j < shrink; j++)
          for (int i = 0; i < shrink; i++) {
            uint16_t q = t[row.p[j] * TILE_SIZE + col.p[i]];
            r += q >> 11; g += (q >> 5) & 63; b += q & 31;
          }
        int n = shrink * shrink;
        to_px[x] = restyle((Color)(((r + n / 2) / n << 11) | ((g + n / 2) / n << 5) | ((b + n / 2) / n)), plan.style);
        continue;
      }
      const int wx = col.w, wy = row.w;
      uint16_t p00 = ta[col.p[0]], p01 = ta[col.p[1]], p10 = tb[col.p[0]], p11 = tb[col.p[1]];
      int w00 = (256 - wx) * (256 - wy), w01 = wx * (256 - wy), w10 = (256 - wx) * wy, w11 = wx * wy;   // sum to 65536
      int r = ((p00 >> 11) * w00 + (p01 >> 11) * w01 + (p10 >> 11) * w10 + (p11 >> 11) * w11 + 32768) >> 16;
      int g = (((p00 >> 5) & 63) * w00 + ((p01 >> 5) & 63) * w01 + ((p10 >> 5) & 63) * w10 + ((p11 >> 5) & 63) * w11 + 32768) >> 16;
      int b = ((p00 & 31) * w00 + (p01 & 31) * w01 + (p10 & 31) * w10 + (p11 & 31) * w11 + 32768) >> 16;
      to_px[x] = restyle((Color)((r << 11) | (g << 5) | b), plan.style);
    }
  }
}

void finishMap(MapImage &out, int missing) {
  out.missing = missing;
  out.version++;
  out.ready = true;
}

int composeMap(MapImage &out, TileSource &src, double home_lat, double home_lon, float range_km, MapStyle style, int detail) {
  static MapPlan plan;
  planMap(plan, out, home_lat, home_lon, range_km, style, detail);
  int missing = 0, x, y;
  for (int i = 0; i < plan.tiles(); i++) {
    if (!plan.where(i, x, y)) continue;
    const uint16_t *t = src.tile(plan.zoom, x, y);
    if (t) drawMapTile(out, plan, i, t); else missing++;
  }
  finishMap(out, missing);
  return missing;
}

}  // namespace rm
