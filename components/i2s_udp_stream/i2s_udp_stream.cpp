#include "i2s_udp_stream.h"

#include <driver/i2s_std.h>
#include <driver/i2s_types.h>
#include <lwip/sockets.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "esphome/core/log.h"
#include "esphome/components/network/util.h"

static const char* TAG = "i2s_udp";

namespace esphome {
namespace i2s_udp {

void I2SUdpStream::setup() {
  ESP_LOGE(TAG, "### SETUP START ###");
  ESP_LOGI(TAG, "setup() called — all init disabled for test");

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
  ESP_LOGI(TAG, "i2s_new_channel OK");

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
  ESP_LOGI(TAG, "i2s_channel_init_std_mode OK");

  err = i2s_channel_enable(rx_handle_);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
    this->mark_failed();
    return;
  }
  ESP_LOGI(TAG, "i2s_channel_enable OK");

  xTaskCreate(stream_task, "i2s_udp", 8192, this, 5, nullptr);
  ESP_LOGE(TAG, "### STREAMING STARTED ###");
}

void I2SUdpStream::stream_task(void* arg) {
  auto* self = static_cast<I2SUdpStream*>(arg);
  auto rx_handle = static_cast<i2s_chan_handle_t>(self->rx_handle_);

  // Wait for Wi-Fi to be connected before creating socket
  while (!esphome::network::is_connected()) {
    vTaskDelay(pdMS_TO_TICKS(500));
  }
  // Extra delay to let lwIP finish initializing
  vTaskDelay(pdMS_TO_TICKS(1000));

  int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock < 0) {
    ESP_LOGE("i2s_udp", "socket() failed");
    vTaskDelete(nullptr);
    return;
  }

  struct sockaddr_in dest_addr{};
  dest_addr.sin_family = AF_INET;
  dest_addr.sin_port   = htons(self->port_);
  inet_aton(self->ip_.c_str(), &dest_addr.sin_addr);

  int32_t* buf = static_cast<int32_t*>(malloc(self->buffer_size_));

  for (;;) {
    size_t bytes_read = 0;
    esp_err_t err = i2s_channel_read(rx_handle, buf, self->buffer_size_,
                                     &bytes_read, pdMS_TO_TICKS(100));

    if (err == ESP_OK && bytes_read > 0) {
      sendto(sock, buf, bytes_read, 0,
             (struct sockaddr*) &dest_addr, sizeof(dest_addr));
    }
    // ESP_ERR_TIMEOUT is normal during startup — just continue
  }
}

}  // namespace i2s_udp
}  // namespace esphome
