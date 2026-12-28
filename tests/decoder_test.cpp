// Checks the shortcuts of the decoder (blocks that did not change are not written, not packed and not drawn):
// every picture must be identical to the one of the plain ELV1 decoder.
//
//   g++ -std=c++17 -O2 -w -o decoder_test decoder_test.cpp && ./decoder_test recording.bin
//
// recording.bin: the frames of one tile as p4cam sends them, without the 8 byte header. record.py makes one.
#include <cstdio>
#include <cstdlib>
#include <vector>
#define ELV_MAXW 1280
#include "../components/p4_live_video/elv_dec.h"
#include "../components/p4_live_video/blocks.h"
using namespace esphome::p4_live_video;

static constexpr int W = 624, H = 352, MW = W / 16, MH = H / 16, N = W * H * 3 / 2, RING = 3;

struct Memory {
  std::vector<uint8_t> room = std::vector<uint8_t>(RING * (N + 128) + 64);
  uint8_t *slot[elv::NREF];
  elv::Work *work = (elv::Work *) aligned_alloc(64, (sizeof(elv::Work) + 63) & ~63);
  Memory() {
    memset(work, 0, sizeof *work);
    auto *p = (uint8_t *) (((uintptr_t) room.data() + 63) & ~(uintptr_t) 63);
    for (int i = 0; i < elv::NREF; i++) slot[i] = p + (i % RING) * ((N + 127) / 64 * 64);
  }
};

int main(int argc, char **argv) {
  FILE *f = argc > 1 ? fopen(argv[1], "rb") : nullptr;
  if (!f) { puts("decoder_test recording.bin"); return 2; }
  std::vector<uint8_t> d(1 << 25);
  const size_t n = fread(d.data(), 1, d.size(), f);
  Memory plain, quick;
  std::vector<uint8_t> moved(MW * MH), history(MW * MH), dirty(MW * MH), all(MW * MH), want(N), got(N);
  elv::Decoder a, b;
  a.init(plain.work, W, H, plain.slot);
  int pictures = 0, wrong = 0, wrong_packed = 0;
  long written = 0;
  for (size_t p = 0; p < n;) {
    const auto r = a.decode(&d[p], n - p);
    if (!r.ok) { puts("damaged recording"); return 2; }
    b = elv::Decoder();
    b.init(quick.work, W, H, quick.slot);
    b.moved = moved.data(); b.history = history.data(); b.ring = RING;
    if (r.type == elv::FRAME_I) memset(history.data(), 0xff, history.size());
    b.decode(&d[p], n - p);
    p += elv::HDR + r.size;
    pictures++;
    wrong += memcmp(plain.slot[r.store], quick.slot[r.store], N) != 0;
    mark(moved.data(), MW, MH, dirty.data());
    if (pictures % 3) {   // every third picture is left out, as when the display is busy
      memset(all.data(), 1, all.size());
      pack(plain.slot[r.store], W, H, want.data(), all.data());
      pack(quick.slot[r.store], W, H, got.data(), dirty.data());
      wrong_packed += want != got;
    }
    for (auto h : history) written += h != 0;
  }
  printf("%d pictures, %d decoded differently, %d packed differently, %.0f%% of the blocks written\n", pictures, wrong, wrong_packed, 100. * written / pictures / (MW * MH));
  return !pictures || wrong || wrong_packed;
}
