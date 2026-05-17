#pragma once

#include <driver/i2s_std.h>
#include <string>
#include "esphome/core/component.h"

namespace esphome {
namespace i2s_udp {

class I2SUdpStream : public Component {
 public:
  void set_pins(int sck, int ws, int sd) { sck_ = sck; ws_ = ws; sd_ = sd; }
  void set_target(const std::string& ip, uint16_t port) { ip_ = ip; port_ = port; }
  void set_sample_rate(uint32_t sr) { sample_rate_ = sr; }
  void set_buffer_size(size_t sz) { buffer_size_ = sz; }

  void setup() override;
  void loop() override {}
  float get_setup_priority() const override { return setup_priority::DATA; }

 private:
  static void stream_task(void* arg);

  int sck_{};
  int ws_{};
  int sd_{};
  std::string ip_;
  uint16_t port_{12345};
  uint32_t sample_rate_{48000};
  size_t buffer_size_{1024};
  i2s_chan_handle_t rx_handle_{nullptr};
};

}  // namespace i2s_udp
}  // namespace esphome
