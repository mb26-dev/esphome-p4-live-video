// Receives and unpacks the video. Decoder: ELV1 by Emre Sürücü (elv.h, elv_dec.h, MIT licence in elv.h).
#pragma GCC optimize("O3")
#define ELV_MAXW 1280
#include "elv_dec.h"
#include "video.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include <cstring>
namespace esphome::p4_live_video {
static const char *const TAG = "p4_live_video";
static constexpr int RING = 3;                                   // pictures kept: one is the reference, one may still be on its way to the display, one is written
static constexpr int UNITS = 4;                                  // a tile, or one of the four strips of the full picture
static constexpr int STRIP_Y[UNITS + 1] = {0, 192, 368, 544, FULL_H};
static_assert(TILE_W * TILE_H <= 1280 * 192 && TILE_W % 16 == 0 && TILE_H % 16 == 0, "tile size: multiples of 16, not larger than a strip");
static constexpr size_t FRAME = (1280 * 192 * 3 / 2 + 64 + 63) / 64 * 64;   // tiles and full picture never run together, they share this memory
static elv::Work *work[2]{};                                     // one per core, in the fast internal memory
static uint8_t *mem = nullptr;
struct Unit {                                                    // everything that belongs to one stream of pictures
  int have = 0;                                                  // camera + 1 (+ 100 for a strip) whose pictures are in the memory
  int at = -1;                                                   // number of the newest picture
  elv::Contexts *ctx = nullptr;
  uint8_t *moved = nullptr, *history = nullptr;                  // per macroblock, for the decoder
  uint8_t *dirty[RING]{}, *pending = nullptr;                    // changed in the picture of this ring place; changed since the last picture that was packed
};
static Unit un[UNITS];
static SemaphoreHandle_t strips = nullptr;                        // the two cores share the state of the four strips
static uint8_t *at(int unit, int i) { return mem + (unit * RING + i) * FRAME; }

bool VideoReceiver::begin(uint16_t port, std::function<bool(int)> allowed) {
  port_ = port; allowed_ = std::move(allowed);
  lock_ = xSemaphoreCreateMutex(); strips = xSemaphoreCreateMutex(); if (!lock_ || !strips) return false;
  for (int i = 0; i < 2; i++) {
    queue_[i] = xQueueCreate(16, sizeof(Packet)); work[i] = (elv::Work *) heap_caps_aligned_calloc(64, 1, sizeof(elv::Work), MALLOC_CAP_INTERNAL);
    if (!work[i]) { ESP_LOGW(TAG, "No internal memory for the video, decoding will be slow"); work[i] = (elv::Work *) heap_caps_aligned_calloc(64, 1, sizeof(elv::Work), MALLOC_CAP_SPIRAM); }
    if (!queue_[i] || !work[i]) return false;
  }
  me_ = this;
  // core 0 also serves the network, core 1 the interface (priority 1, shares its time with the decoder)
  return xTaskCreatePinnedToCore(decode_task_, "p4dec0", 6144, (void *) 0, 2, nullptr, 0) == pdPASS && xTaskCreatePinnedToCore(decode_task_, "p4dec1", 6144, (void *) 1, 1, nullptr, 1) == pdPASS && xTaskCreatePinnedToCore(net_task_, "p4net", 4096, this, 3, nullptr, 0) == pdPASS;
}
void VideoReceiver::send_(char cmd, int slot, int cam, int kind) {
  uint8_t b[4] = {(uint8_t) cmd, (uint8_t) slot, (uint8_t) cam, (uint8_t) kind};
  xSemaphoreTake((SemaphoreHandle_t) lock_, portMAX_DELAY); int s = sock_; if (s >= 0) ::send(s, b, 4, 0); xSemaphoreGive((SemaphoreHandle_t) lock_);
}
void VideoReceiver::start(int slot, int cam, bool full) { cam_[slot] = cam + 1; send_('S', slot, cam, full); }
void VideoReceiver::stop(int slot) { if (cam_[slot].exchange(0)) send_('X', slot); }

static bool read_all(int s, uint8_t *b, size_t n) { while (n) { int k = ::recv(s, b, n, 0); if (k <= 0) return false; b += k; n -= k; } return true; }
void VideoReceiver::net_task_(void *arg) {
  auto *v = (VideoReceiver *) arg; int ls = -1;
  for (;;) {
    if (ls < 0) {
      vTaskDelay(pdMS_TO_TICKS(3000));
      ls = ::socket(AF_INET, SOCK_STREAM, 0); if (ls < 0) continue;
      int on = 1; ::setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
      sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(v->port_); a.sin_addr.s_addr = htonl(INADDR_ANY);
      if (::bind(ls, (sockaddr *) &a, sizeof a) != 0 || ::listen(ls, 1) != 0) { ::close(ls); ls = -1; continue; }
    }
    int s = ::accept(ls, nullptr, nullptr); if (s < 0) { ::close(ls); ls = -1; continue; }
    if (!v->allowed_(s)) { ::close(s); continue; }
    int on = 1, idle = 20, every = 5, count = 3; ::setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on); ::setsockopt(s, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle); ::setsockopt(s, IPPROTO_TCP, TCP_KEEPINTVL, &every, sizeof every); ::setsockopt(s, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof count); ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    if (!mem) {
      mem = (uint8_t *) heap_caps_aligned_calloc(64, 1, FRAME * RING * UNITS + 256, MALLOC_CAP_SPIRAM); bool ok = mem;
      for (auto &u : un) { u.ctx = (elv::Contexts *) heap_caps_calloc(3, sizeof(elv::Contexts), MALLOC_CAP_SPIRAM); u.moved = (uint8_t *) heap_caps_calloc(1, 2000, MALLOC_CAP_SPIRAM); u.pending = (uint8_t *) heap_caps_calloc(1, 2000, MALLOC_CAP_SPIRAM); for (auto &d : u.dirty) { d = (uint8_t *) heap_caps_calloc(1, 2000, MALLOC_CAP_SPIRAM); ok = ok && d; } u.history = (uint8_t *) heap_caps_calloc(1, 2000, MALLOC_CAP_SPIRAM); ok = ok && u.ctx && u.moved && u.pending && u.history; }
      if (!ok) { ESP_LOGE(TAG, "No memory for the video"); ::close(s); vTaskDelete(nullptr); return; }
    }
    for (auto &u : un) u.have = 0;
    v->sock_ = s; ESP_LOGI(TAG, "Server connected");
    uint8_t h[8];
    while (read_all(s, h, 8)) {
      Packet p{h[1], h[2], (uint8_t) (h[3] & 3), (uint32_t) (h[4] | h[5] << 8 | h[6] << 16), nullptr};
      if (h[0] != 'V' || p.slot >= SLOTS || p.len < elv::HDR || p.len > 700000) { ESP_LOGW(TAG, "Unexpected data"); break; }
      p.data = (uint8_t *) heap_caps_malloc(p.len, MALLOC_CAP_SPIRAM); if (!p.data) { ESP_LOGW(TAG, "No memory for a picture"); break; }
      if (!read_all(s, p.data, p.len)) { heap_caps_free(p.data); break; }
      if (xQueueSend((QueueHandle_t) v->queue_[(p.slot == FULL ? p.strip : p.slot) & 1], &p, pdMS_TO_TICKS(3000)) != pdTRUE) { heap_caps_free(p.data); break; }
    }
    xSemaphoreTake((SemaphoreHandle_t) v->lock_, portMAX_DELAY); v->sock_ = -1; ::close(s); xSemaphoreGive((SemaphoreHandle_t) v->lock_);
    ESP_LOGI(TAG, "Server gone");
  }
}

void VideoReceiver::decode_task_(void *arg) {
  auto *v = me_; const int core = (int) (intptr_t) arg; elv::Work *const w = work[core]; elv::Decoder dc; Packet p; uint32_t us = 0, n = 0, pus = 0, pn = 0;
  for (;;) {
    if (xQueueReceive((QueueHandle_t) v->queue_[core], &p, portMAX_DELAY) != pdTRUE) continue;
    const bool full = p.slot == FULL; const int unit = full ? p.strip : p.slot, id = p.cam + 1 + (full ? 100 : 0);
    if (v->cam_[p.slot] == p.cam + 1) {
      Unit &u = un[unit]; const int W = full ? FULL_W : TILE_W, H = full ? STRIP_Y[unit + 1] - STRIP_Y[unit] : TILE_H, mw = W / 16, mh = H / 16;
      if ((p.data[3] & 3) == elv::FRAME_I) { u.have = id; u.at = -1; }
      bool ok = u.have == id; int store = 0;
      if (ok) {
        const int64_t t = esp_timer_get_time();
        uint8_t *slots[elv::NREF]; for (int i = 0; i < elv::NREF; i++) slots[i] = at(unit, i % RING);
        dc = elv::Decoder(); dc.init(w, W, H, slots); dc.moved = u.moved; dc.history = u.history; dc.ring = RING; if ((p.data[3] & 3) == elv::FRAME_I) memset(u.history, 0xff, mw * mh);
        memcpy(w->contexts, u.ctx, sizeof w->contexts); auto r = dc.decode(p.data, p.len); memcpy(u.ctx, w->contexts, sizeof w->contexts);
        ok = r.ok;
        if (ok) { if (full) xSemaphoreTake(strips, portMAX_DELAY); store = r.store % RING; memset(u.dirty[store], 0, mw * mh); mark(u.moved, mw, mh, u.dirty[store]); u.at = r.disp; if (full) xSemaphoreGive(strips); }
        us += esp_timer_get_time() - t; n++;
      }
      if (!ok) { u.have = 0; v->send_('K', p.slot); }
      else {
        const int64_t t = esp_timer_get_time(); bool complete = true; uint8_t *to = nullptr; Area area[AREAS]; int an = 0;
        // One core may be ahead by a picture or two. The last strip of a picture brings exactly this picture to the screen, the
        // ring still holds it: the server sends the third picture after it only when this one was confirmed.
        if (full) { xSemaphoreTake(strips, portMAX_DELAY); for (auto &k : un) complete = complete && k.have == id && k.at >= u.at; }
        if (complete) {
          to = v->target(p.slot);
          for (int i = full ? 0 : unit; i < (full ? UNITS : unit + 1); i++) {
            const int y = full ? STRIP_Y[i] : 0, h = full ? STRIP_Y[i + 1] - y : H; auto &k = un[i];
            for (int j = 0; j < mw * h / 16; j++) k.pending[j] |= k.dirty[store][j];
            if (to) { an = areas(k.pending, mw, h / 16, y, area, an); pack(at(i, store), W, h, to + y * W * 3 / 2, k.pending); }
          }
        }
        if (full) xSemaphoreGive(strips);
        if (to) { pus += esp_timer_get_time() - t; pn++; }
        if (complete) { v->on_picture(p.slot, p.cam, to != nullptr, p.len * (full ? UNITS : 1), area, an); v->send_('A', p.slot); }
      }
      if (n >= 32) { v->decode_us = us / n; v->pack_us = pn ? pus / pn : 0; us = n = pus = pn = 0; }
    }
    heap_caps_free(p.data);
  }
}
VideoReceiver *VideoReceiver::me_ = nullptr;
}  // namespace esphome::p4_live_video
