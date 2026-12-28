#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include "blocks.h"
namespace esphome::p4_live_video {
#ifndef P4_LIVE_VIDEO_TILE_W
#define P4_LIVE_VIDEO_TILE_W 624
#define P4_LIVE_VIDEO_TILE_H 352
#endif
static constexpr int TILE_W = P4_LIVE_VIDEO_TILE_W, TILE_H = P4_LIVE_VIDEO_TILE_H, FULL_W = 1280, FULL_H = 720;

// Network and decoder, without any drawing. The server p4cam connects to this port and sends what start() asks for.
class VideoReceiver {
 public:
  static constexpr int FULL = 4, SLOTS = 5;   // slots 0 to 3: tiles, 4: the full picture
  bool begin(uint16_t port, std::function<bool(int)> allowed);
  bool connected() const { return sock_ >= 0; }
  void start(int slot, int cam, bool full);
  void stop(int slot);
  std::function<uint8_t *(int slot)> target;                                  // where the next picture goes, packed YUV420; none while the screen is busy with the last one
  std::function<void(int slot, int cam, bool packed, size_t bytes, const Area *area, int areas)> on_picture;   // from the decoder task; packed: it is in target(), bytes: size on the network
  std::atomic<int> decode_us{0}, pack_us{0};   // mean time per picture, for /status

 protected:
  struct Packet { uint8_t slot, cam, strip; uint32_t len; uint8_t *data; };
  static void net_task_(void *), decode_task_(void *);
  void send_(char cmd, int slot, int cam = 0, int kind = 0);
  std::function<bool(int)> allowed_;
  uint16_t port_ = 0;
  std::atomic<int> sock_{-1};
  std::atomic<int> cam_[SLOTS]{};       // camera + 1, 0 = stopped
  void *queue_[2]{}, *lock_ = nullptr;
  static VideoReceiver *me_;
};
}  // namespace esphome::p4_live_video
