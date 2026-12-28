#pragma once
// Work on macroblocks (16x16): which ones changed, and how they get to the display.
#include <algorithm>
#include <cstdint>
#include <cstring>
namespace esphome::p4_live_video {
struct Area { int16_t x, y, w, h; };   // part of a picture that changed
static constexpr int AREAS = 32;

// Bands of two block rows, each from the first to the last changed block
static inline int areas(const uint8_t *dirty, int mw, int mh, int y0, Area *a, int n) {
  for (int y = 0; y < mh; y += 2) {
    int l = mw, r = -1; const int e = std::min(mh, y + 2); for (int j = y; j < e; j++) for (int x = 0; x < mw; x++) if (dirty[j * mw + x]) { l = std::min(l, x); r = std::max(r, x); }
    if (r >= 0 && n < AREAS) a[n++] = Area{(int16_t) (l * 16), (int16_t) (y0 + y * 16), (int16_t) ((r - l + 1) * 16), (int16_t) ((e - y) * 16)};
  }
  return n;
}
// Three planes to the packed layout of the PPA (odd rows U Y Y, even rows V Y Y), only the macroblocks that changed
static inline void pack(const uint8_t *p, int w, int h, uint8_t *o, uint8_t *dirty) {
  const uint8_t *u = p + w * h, *v = u + w * h / 4; const int mw = w / 16;
  for (int my = 0; my < h / 16; my++) for (int mx = 0; mx < mw; mx++) {
    if (!dirty[my * mw + mx]) continue;
    int run = 1; while (mx + run < mw && dirty[my * mw + mx + run]) run++;
    memset(dirty + my * mw + mx, 0, run);
    for (int y = my * 16; y < my * 16 + 16; y++) {
      auto *a = (const uint32_t *) (p + y * w + mx * 16); auto *c = (const uint32_t *) ((y & 1 ? v : u) + (y >> 1) * (w / 2) + mx * 8); auto *d = (uint32_t *) (o + (y * w + mx * 16) * 3 / 2);
      for (int k2 = run * 2; k2; k2--) {
        const uint32_t y0 = *a++, y1 = *a++, k = *c++;
        *d++ = (k & 0xff) | (y0 & 0xffff) << 8 | (k & 0xff00) << 16;
        *d++ = y0 >> 16 | (k & 0xff0000) | y1 << 24;
        *d++ = (y1 >> 8 & 0xff) | (k >> 24) << 8 | (y1 & 0xffff0000);
      }
    }
    mx += run;
  }
}
// The filter between the blocks also changes the edge of the neighbours
static inline void mark(const uint8_t *moved, int mw, int mh, uint8_t *dirty) {
  for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) if (moved[y * mw + x]) for (int j = std::max(0, y - 1); j <= std::min(mh - 1, y + 1); j++) for (int i = std::max(0, x - 1); i <= std::min(mw - 1, x + 1); i++) dirty[j * mw + i] = 1;
}
}  // namespace esphome::p4_live_video
