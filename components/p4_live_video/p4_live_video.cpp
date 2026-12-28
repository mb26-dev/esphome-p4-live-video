#include "p4_live_video.h"
#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "lwip/sockets.h"

namespace esphome::p4_live_video {
static const char *const TAG = "p4_live_video";

// ESPHome does not hand out the panel handle of the display. An explicit instantiation may name a protected member.
esp_lcd_panel_handle_t panel_handle(mipi_dsi::MipiDsi &d);
template<esp_lcd_panel_handle_t mipi_dsi::MipiDsi::*M> struct PanelAccess {
  friend esp_lcd_panel_handle_t panel_handle(mipi_dsi::MipiDsi &d) { return d.*M; }
};
template struct PanelAccess<&mipi_dsi::MipiDsi::handle_>;

void P4LiveVideo::setup() {
  pw_ = display_->get_width_internal();
  ph_ = display_->get_height_internal();
  if (panel_handle(*display_) == nullptr || esp_lcd_dpi_panel_get_frame_buffer(panel_handle(*display_), 1, &fb_) != ESP_OK) {
    ESP_LOGE(TAG, "No access to the frame buffer of the display");
    return this->mark_failed();
  }
  ppa_client_config_t c{};
  c.oper_type = PPA_OPERATION_SRM;
  c.max_pending_trans_num = 1;
  if (ppa_register_client(&c, (ppa_client_handle_t *) &ppa_) != ESP_OK) {
    ESP_LOGE(TAG, "No PPA");
    return this->mark_failed();
  }
  // Four tiles and the full picture never run together, they share one piece of memory
  const size_t tile = (TILE_W * TILE_H * 3 / 2 + 63) / 64 * 64, all = std::max<size_t>(tile * 4, FULL_W * FULL_H * 3 / 2);
  auto *mem = (uint8_t *) heap_caps_aligned_calloc(64, 1, all, MALLOC_CAP_SPIRAM);
  if (mem == nullptr) {
    ESP_LOGE(TAG, "Not enough PSRAM");
    return this->mark_failed();
  }
  for (int i = 0; i < 4; i++) s_[i].yuv = mem + i * tile;
  s_[VideoReceiver::FULL].yuv = mem;
  // Both run in the decoder tasks
  video_.target = [this](int i) { return s_[i].ready ? nullptr : s_[i].yuv; };
  video_.on_picture = [this](int i, int camera, bool packed, size_t bytes, const Area *area, int areas) {
    auto &s = s_[i];
    if (!packed || s.camera != camera) return;
    std::copy(area, area + areas, s.area);
    s.areas = areas;
    s.ready = true;
  };
  if (!video_.begin(port_, [this](int sock) { return this->allowed_(sock); })) {
    ESP_LOGE(TAG, "The video receiver did not start");
    return this->mark_failed();
  }
  clear_();
  if (start_) show_tiles();
}

void P4LiveVideo::dump_config() {
  ESP_LOGCONFIG(TAG, "P4 Live Video:\n  Port: %u\n  Allowed server: %s\n  Display: %d x %d, picture turned by %d degrees\n  Tiles: %d with %d x %d",
                port_, allow_.empty() ? "any" : allow_.c_str(), pw_, ph_, rotation_, tiles_, TILE_W, TILE_H);
}

bool P4LiveVideo::allowed_(int sock) const {
  if (allow_.empty()) return true;
  sockaddr_storage a{};
  socklen_t n = sizeof a;
  char ip[48] = "";
  if (getpeername(sock, (sockaddr *) &a, &n) != 0) return false;
  if (a.ss_family == AF_INET) inet_ntop(AF_INET, &((sockaddr_in *) &a)->sin_addr, ip, sizeof ip);
#if LWIP_IPV6
  else if (a.ss_family == AF_INET6) inet_ntop(AF_INET6, &((sockaddr_in6 *) &a)->sin6_addr, ip, sizeof ip);
#endif
  const char *v4 = strrchr(ip, ':');   // ::FFFF:192.168.1.50
  if (allow_ == (v4 ? v4 + 1 : ip)) return true;
  ESP_LOGW(TAG, "Connection from %s refused", ip);
  return false;
}

void P4LiveVideo::set_(int slot, int camera, int x, int y) {
  auto &s = s_[slot];
  if (s.camera >= 0) video_.stop(slot);
  s.camera = camera; s.x = x; s.y = y; s.ready = false; s.shown = 0; s.fps = 0;
  if (camera >= 0 && video_.connected()) video_.start(slot, camera, slot == VideoReceiver::FULL);
}
void P4LiveVideo::show_tiles() {
  hide();
  for (int i = 0; i < tiles_; i++) set_(i, tile_[i].camera, tile_[i].x, tile_[i].y);
}
void P4LiveVideo::show_full(int camera) {
  hide();
  set_(VideoReceiver::FULL, camera, full_x_, full_y_);
}
void P4LiveVideo::hide() {
  for (int i = 0; i < VideoReceiver::SLOTS; i++) set_(i, -1, 0, 0);
  clear_();
}
void P4LiveVideo::clear_() {
  if (fb_ == nullptr) return;
  memset(fb_, 0, pw_ * ph_ * 2);
  esp_cache_msync(fb_, pw_ * ph_ * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
}

// (s.x, s.y) and the area count in the picture as you see it, the frame buffer counts in the way the panel is mounted
bool P4LiveVideo::draw_(const Slot &s, int w, int h, const Area &a) {
  ppa_srm_oper_config_t c{};
  c.in.buffer = s.yuv;
  c.in.pic_w = w; c.in.pic_h = h;
  c.in.block_w = a.w; c.in.block_h = a.h;
  c.in.block_offset_x = a.x; c.in.block_offset_y = a.y;
  c.in.srm_cm = PPA_SRM_COLOR_MODE_YUV420;
  c.in.yuv_range = PPA_COLOR_RANGE_LIMIT;
  c.in.yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601;
  c.out.buffer = fb_;
  c.out.buffer_size = pw_ * ph_ * 2;
  c.out.pic_w = pw_; c.out.pic_h = ph_;
  c.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  const int x = s.x + a.x, y = s.y + a.y;
  switch (rotation_) {   // clockwise here, the PPA counts the other way round
    case 90: c.rotation_angle = PPA_SRM_ROTATION_ANGLE_270; c.out.block_offset_x = pw_ - y - a.h; c.out.block_offset_y = x; break;
    case 180: c.rotation_angle = PPA_SRM_ROTATION_ANGLE_180; c.out.block_offset_x = pw_ - x - a.w; c.out.block_offset_y = ph_ - y - a.h; break;
    case 270: c.rotation_angle = PPA_SRM_ROTATION_ANGLE_90; c.out.block_offset_x = y; c.out.block_offset_y = ph_ - x - a.w; break;
    default: c.rotation_angle = PPA_SRM_ROTATION_ANGLE_0; c.out.block_offset_x = x; c.out.block_offset_y = y; break;
  }
  c.scale_x = c.scale_y = 1.0f;
  c.mode = PPA_TRANS_MODE_BLOCKING;
  return ppa_do_scale_rotate_mirror((ppa_client_handle_t) ppa_, &c) == ESP_OK;
}

void P4LiveVideo::loop() {
  const bool on = video_.connected();
  if (on && !was_connected_)
    for (int i = 0; i < VideoReceiver::SLOTS; i++) if (s_[i].camera >= 0) video_.start(i, s_[i].camera, i == VideoReceiver::FULL);
  was_connected_ = on;

  for (int i = 0; i < VideoReceiver::SLOTS; i++) {
    auto &s = s_[i];
    if (!s.ready) continue;
    const bool full = i == VideoReceiver::FULL;
    if (s.camera >= 0) {
      for (int k = 0; k < s.areas; k++)
        if (!draw_(s, full ? FULL_W : TILE_W, full ? FULL_H : TILE_H, s.area[k])) { ESP_LOGW(TAG, "Picture %d does not fit on the display", i); break; }
      s.shown++;
    }
    s.ready = false;
  }

  const uint32_t now = millis();
  if (now - fps_ms_ >= 3000) {
    for (auto &s : s_) { s.fps = s.shown * 1000.0f / (now - fps_ms_); s.shown = 0; }
    fps_ms_ = now;
    if (on && now - log_ms_ >= 15000) {
      log_ms_ = now;
      ESP_LOGD(TAG, "Pictures per second: %.1f %.1f %.1f %.1f, full %.1f; decoding %d us, packing %d us", s_[0].fps, s_[1].fps, s_[2].fps, s_[3].fps, s_[4].fps, (int) video_.decode_us, (int) video_.pack_us);
    }
  }
}

}  // namespace esphome::p4_live_video
