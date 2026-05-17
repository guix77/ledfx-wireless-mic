#include "i2s_mic_stream_sensor.h"

#include <cmath>
#include <driver/i2s_std.h>
#include <driver/i2s_types.h>
#include <lwip/sockets.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "esphome/core/log.h"
#include "esphome/components/network/util.h"

static const char* TAG = "i2s_mic_stream_sensor";

namespace esphome {
namespace i2s_mic_stream_sensor {

void I2SMicStreamSensor::setup() {
  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  chan_cfg.dma_desc_num  = 8;
  chan_cfg.dma_frame_num = 256;
  i2s_chan_handle_t rx_handle = nullptr;
  esp_err_t err = i2s_new_channel(&chan_cfg, nullptr, &rx_handle);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
    this->mark_failed();
    return;
  }
  rx_handle_ = rx_handle;

  i2s_std_config_t std_cfg = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate_),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
                  I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = (gpio_num_t) sck_,
      .ws   = (gpio_num_t) ws_,
      .dout = I2S_GPIO_UNUSED,
      .din  = (gpio_num_t) sd_,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;

  err = i2s_channel_init_std_mode(rx_handle_, &std_cfg);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "i2s_channel_init_std_mode failed: %s", esp_err_to_name(err));
    this->mark_failed();
    return;
  }

  err = i2s_channel_enable(rx_handle_);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
    this->mark_failed();
    return;
  }

  if (sound_threshold_num_ != nullptr) sound_threshold_num_->publish_state(-40.0f);
  if (sound_on_delay_num_  != nullptr) sound_on_delay_num_->publish_state(1.0f);
  if (sound_off_delay_num_ != nullptr) sound_off_delay_num_->publish_state(5.0f);
  if (sound_sensor_        != nullptr) sound_sensor_->publish_state(false);

  // CRITICAL: do NOT create the UDP socket here.
  // setup() runs before Wi-Fi — lwIP not yet initialized → crash.
  // Socket creation is deferred to stream_task().

  xTaskCreate(stream_task, "i2s_mic_stream_sensor", 8192, this, 5, nullptr);
  ESP_LOGI(TAG, "Streaming audio to %s:%d at %u Hz", ip_.c_str(), port_, sample_rate_);
}

void I2SMicStreamSensor::loop() {
  if (sound_sensor_ == nullptr)
    return;
  int8_t s = pending_state_.exchange(-1);
  if (s >= 0)
    sound_sensor_->publish_state(s == 1);
}

void I2SMicStreamSensor::stream_task(void* arg) {
  auto* self = static_cast<I2SMicStreamSensor*>(arg);
  auto rx_handle = static_cast<i2s_chan_handle_t>(self->rx_handle_);

  // Wait for Wi-Fi — socket() before Wi-Fi causes lwIP assert crash.
  // Do NOT call esp_task_wdt_add() here either — same issue.
  while (!esphome::network::is_connected()) {
    vTaskDelay(pdMS_TO_TICKS(500));
  }
  vTaskDelay(pdMS_TO_TICKS(1000));

  int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock < 0) {
    ESP_LOGE(TAG, "socket() failed");
    vTaskDelete(nullptr);
    return;
  }

  struct sockaddr_in dest_addr{};
  dest_addr.sin_family = AF_INET;
  dest_addr.sin_port   = htons(self->port_);
  inet_aton(self->ip_.c_str(), &dest_addr.sin_addr);

  int32_t* buf = static_cast<int32_t*>(malloc(self->buffer_size_));

  ESP_LOGI(TAG, "UDP stream task running");

  const uint32_t samples_per_buf    = self->buffer_size_ / sizeof(int32_t);
  const uint32_t buffers_per_window = (self->sample_rate_ + samples_per_buf / 2) / samples_per_buf;

  uint64_t sum_sq    = 0;
  uint32_t buf_count = 0;
  uint32_t on_counter  = 0;
  uint32_t off_counter = 0;

  for (;;) {
    size_t bytes_read = 0;
    esp_err_t err = i2s_channel_read(rx_handle, buf, self->buffer_size_,
                                     &bytes_read, pdMS_TO_TICKS(100));

    if (err == ESP_OK && bytes_read > 0) {
      sendto(sock, buf, bytes_read, 0,
             (struct sockaddr*) &dest_addr, sizeof(dest_addr));

      if (self->sound_sensor_ != nullptr) {
        uint32_t n_samples = bytes_read / sizeof(int32_t);
        for (uint32_t i = 0; i < n_samples; i++) {
          int32_t s16 = buf[i] >> 16;
          sum_sq += (uint64_t)((int64_t)s16 * s16);
        }
        buf_count++;

        if (buf_count >= buffers_per_window) {
          float mean_sq = (float)sum_sq / (float)(buf_count * samples_per_buf);
          float rms     = sqrtf(mean_sq);
          float db      = (rms > 0.0f) ? 20.0f * log10f(rms / 32768.0f) : -80.0f;
          sum_sq    = 0;
          buf_count = 0;

          float threshold = (self->sound_threshold_num_ != nullptr && !std::isnan(self->sound_threshold_num_->state))
                            ? self->sound_threshold_num_->state : -40.0f;
          float on_delay  = (self->sound_on_delay_num_  != nullptr && !std::isnan(self->sound_on_delay_num_->state))
                            ? self->sound_on_delay_num_->state  : 1.0f;
          float off_delay = (self->sound_off_delay_num_ != nullptr && !std::isnan(self->sound_off_delay_num_->state))
                            ? self->sound_off_delay_num_->state : 5.0f;

          if (db >= threshold) {
            on_counter++;
            off_counter = 0;
            if ((float)on_counter >= on_delay) {
              self->pending_state_.store(1);
              on_counter = 0;
            }
          } else {
            off_counter++;
            on_counter = 0;
            if ((float)off_counter >= off_delay) {
              self->pending_state_.store(0);
              off_counter = 0;
            }
          }
        }
      }
    }
  }
}

}  // namespace i2s_mic_stream_sensor
}  // namespace esphome
