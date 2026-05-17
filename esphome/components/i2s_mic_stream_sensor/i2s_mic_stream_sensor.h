#pragma once

#include <atomic>
#include <string>
#include <driver/i2s_std.h>
#include "esphome/core/component.h"
#include "esphome/components/number/number.h"
#include "esphome/components/binary_sensor/binary_sensor.h"

namespace esphome {
namespace i2s_mic_stream_sensor {

class I2SMicStreamSensor : public Component {
 public:
  void set_pins(int sck, int ws, int sd) { sck_ = sck; ws_ = ws; sd_ = sd; }
  void set_target(const std::string& ip, uint16_t port) { ip_ = ip; port_ = port; }
  void set_sample_rate(uint32_t sr) { sample_rate_ = sr; }
  void set_buffer_size(size_t sz) { buffer_size_ = sz; }

  void set_sound_threshold_number(number::Number* n) { sound_threshold_num_ = n; }
  void set_sound_on_delay_number(number::Number* n)  { sound_on_delay_num_  = n; }
  void set_sound_off_delay_number(number::Number* n) { sound_off_delay_num_ = n; }
  void set_sound_sensor(binary_sensor::BinarySensor* s) { sound_sensor_ = s; }

  void setup() override;
  void loop() override;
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

  number::Number*              sound_threshold_num_{nullptr};
  number::Number*              sound_on_delay_num_{nullptr};
  number::Number*              sound_off_delay_num_{nullptr};
  binary_sensor::BinarySensor* sound_sensor_{nullptr};

  // -1: no pending publish  0: publish OFF  1: publish ON
  std::atomic<int8_t> pending_state_{-1};
};

}  // namespace i2s_mic_stream_sensor
}  // namespace esphome
