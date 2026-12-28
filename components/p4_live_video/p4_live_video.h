#pragma once
#include "esphome/components/display/display.h"
#include "esphome/components/mipi_dsi/mipi_dsi.h"
#include "esphome/core/component.h"
#include "video.h"

namespace esphome::p4_live_video {

// Draws the video straight into the frame buffer of a MIPI DSI display. The PPA of the ESP32-P4 converts the
// colours and turns the picture in one step, and only the parts that changed are drawn.
class P4LiveVideo : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::LATE; }

  void set_display(mipi_dsi::MipiDsi *d) { display_ = d; }
  void set_port(uint16_t p) { port_ = p; }
  void set_allow_from(const std::string &a) { allow_ = a; }
  void set_rotation(int degrees) { rotation_ = degrees; }
  void add_tile(int camera, int x, int y) { if (tiles_ < 4) tile_[tiles_++] = Place{camera, x, y}; }
  void set_full_position(int x, int y) { full_x_ = x; full_y_ = y; }
  void set_start_with_tiles(bool b) { start_ = b; }

  void show_tiles();                    // the tiles from the configuration
  void show_full(int camera);           // one camera with 1280 x 720
  void hide();                          // stops the video, the server stops working too
  bool connected() const { return video_.connected(); }
  float fps(int slot) const { return slot >= 0 && slot < VideoReceiver::SLOTS ? s_[slot].fps : 0; }   // 0 to 3 tiles, 4 full picture
  VideoReceiver &receiver() { return video_; }

 protected:
  struct Place { int camera, x, y; };
  struct Slot {
    int camera = -1, x = 0, y = 0;
    uint8_t *yuv = nullptr;             // newest picture, packed as the PPA reads it
    Area area[AREAS];                   // what changed in it
    int areas = 0;
    std::atomic<bool> ready{false};
    uint32_t shown = 0;
    float fps = 0;
  };
  bool allowed_(int socket) const;
  bool draw_(const Slot &s, int w, int h, const Area &a);
  void set_(int slot, int camera, int x, int y);
  void clear_();
  mipi_dsi::MipiDsi *display_{nullptr};
  void *fb_{nullptr}, *ppa_{nullptr};
  int pw_{0}, ph_{0}, rotation_{0};
  std::string allow_;
  uint16_t port_{8081};
  Place tile_[4]{};
  int tiles_{0}, full_x_{0}, full_y_{0};
  bool start_{true}, was_connected_{false};
  uint32_t fps_ms_{0}, log_ms_{0};
  VideoReceiver video_;
  Slot s_[VideoReceiver::SLOTS];
};

}  // namespace esphome::p4_live_video
