# CLAUDE.md — Wireless microphone for LedFx via ESP32

## Goal

Stream live audio from an INMP441 microphone (wired to an ESP32 DevKit) to a
headless server called **Nestor**, so that **LedFx** (running in Docker) can
use it as an audio source to drive LED lighting effects.

The full pipeline is:

```
INMP441 → I2S → ESP32 → UDP (raw PCM) → socat → pacat → PulseAudio → LedFx FFT → LEDs
```

**This pipeline is validated and working.**

---

## Hardware

- **Board**: ESP32 DevKit (`esp32dev`)
- **Framework**: `esp-idf` (not Arduino)
- **Microphone**: INMP441 (I2S MEMS) — L/R pin wired to GND → left channel

### I2S wiring

| INMP441 pin | ESP32 GPIO | Role        |
|-------------|-----------|-------------|
| SCK         | GPIO21    | BCLK        |
| WS          | GPIO5     | LRCLK / WS  |
| SD          | GPIO26    | DIN         |
| VDD         | 3V3       | Power       |
| GND         | GND       | Ground      |
| L/R         | GND       | Left channel select |

> ⚠️ GPIO5 is a strapping pin on ESP32 — works fine for I2S but prints a
> warning at boot. Acceptable for this use case.

---

## Audio stream specification

| Parameter   | Value                                           |
|-------------|------------------------------------------------|
| Sample rate | **48000 Hz**                                   |
| Bit depth   | **32-bit signed little-endian** (`s32le`)      |
| Channels    | **1 (mono, left slot)**                        |
| Transport   | **UDP** — raw, no header, fire-and-forget      |
| Packet size | **1024 bytes** (256 samples × 4 bytes, ~5.3 ms) |

48000 Hz chosen over 44100 Hz: cleaner integer divisor in the ESP32 I2S PLL
clock tree → more stable clock.

The INMP441 outputs 18–24 bits of useful data inside a 32-bit I2S slot.
Standard behaviour, no impact on LedFx FFT.

UDP packet loss = a few ms of silence → invisible on LED effects.
No sequence numbers or headers needed.

---

## ESPHome external component `i2s_mic_stream_sensor`

ESPHome's native `microphone: platform: i2s_audio` is **broken** on ESP32
DevKit + esp-idf in 2025 (`on_data` callback never fires — confirmed open bug).
The solution is a custom external component calling the esp-idf I2S API directly.

### File structure

```
esphome/components/
└── i2s_mic_stream_sensor/
    ├── __init__.py        # ESPHome config schema + code generation
    ├── i2s_mic_stream_sensor.h   # C++ class declaration
    └── i2s_mic_stream_sensor.cpp # Implementation
```

---

### `__init__.py`

```python
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID
from esphome.components.esp32 import include_builtin_idf_component

i2s_mic_stream_sensor_ns = cg.esphome_ns.namespace("i2s_mic_stream_sensor")
I2SMicStreamSensor = i2s_mic_stream_sensor_ns.class_("I2SMicStreamSensor", cg.Component)

CONFIG_SCHEMA = cv.Schema({
    cv.GenerateID(): cv.declare_id(I2SMicStreamSensor),
    cv.Required("sck_pin"):                          cv.positive_int,
    cv.Required("ws_pin"):                           cv.positive_int,
    cv.Required("sd_pin"):                           cv.positive_int,
    cv.Required("target_ip"):                        cv.string,
    cv.Optional("target_port",  default=12345):      cv.port,
    cv.Optional("sample_rate",  default=48000):      cv.positive_int,
    cv.Optional("buffer_size",  default=1024):       cv.positive_int,
}).extend(cv.COMPONENT_SCHEMA)

async def to_code(config):
    # CRITICAL: esp_driver_i2s is excluded by default in ESPHome esp-idf builds.
    # Without this, the linker fails with "undefined reference to i2s_new_channel".
    include_builtin_idf_component("esp_driver_i2s")

    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_pins(config["sck_pin"], config["ws_pin"], config["sd_pin"]))
    cg.add(var.set_target(config["target_ip"], config["target_port"]))
    cg.add(var.set_sample_rate(config["sample_rate"]))
    cg.add(var.set_buffer_size(config["buffer_size"]))
```

---

### `i2s_mic_stream_sensor.h`

```cpp
#pragma once

#include <string>
#include <driver/i2s_std.h>
#include "esphome/core/component.h"

namespace esphome {
namespace i2s_mic_stream_sensor {

class I2SMicStreamSensor : public Component {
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

  // Declare as i2s_chan_handle_t directly — NOT void*.
  // Using void* causes invalid conversion errors at i2s_channel_init_std_mode()
  // and i2s_channel_enable() call sites.
  i2s_chan_handle_t rx_handle_{nullptr};
};

}  // namespace i2s_mic_stream_sensor
}  // namespace esphome
```

---

### `i2s_mic_stream_sensor.cpp`

```cpp
#include "i2s_mic_stream_sensor.h"

#include <driver/i2s_std.h>
#include <driver/i2s_types.h>
#include <lwip/sockets.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "esphome/components/network/util.h"
#include "esphome/core/log.h"

static const char* TAG = "i2s_mic_stream_sensor";

namespace esphome {
namespace i2s_mic_stream_sensor {

void I2SMicStreamSensor::setup() {
  // Use I2S_NUM_AUTO — lets esp-idf pick a free port.
  // I2S_NUM_0 may already be claimed by another component.
  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  chan_cfg.dma_desc_num  = 8;
  chan_cfg.dma_frame_num = 256;

  esp_err_t err = i2s_new_channel(&chan_cfg, nullptr, &rx_handle_);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
    this->mark_failed();
    return;
  }

  // Philips standard, 32-bit mono, left slot.
  // INMP441 with L/R → GND outputs on the left channel.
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

  // CRITICAL: do NOT create the UDP socket here.
  // setup() runs before Wi-Fi — lwIP not yet initialized → crash.
  // Socket creation is deferred to stream_task().

  xTaskCreate(stream_task, "i2s_mic_stream_sensor", 8192, this, 5, nullptr);
  ESP_LOGI(TAG, "Streaming audio to %s:%d at %u Hz", ip_.c_str(), port_, sample_rate_);
}

void I2SMicStreamSensor::stream_task(void* arg) {
  auto* self = static_cast<I2SMicStreamSensor*>(arg);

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

  // Allocate buffer once before the loop — never inside.
  int32_t* buf = static_cast<int32_t*>(malloc(self->buffer_size_));

  ESP_LOGI(TAG, "UDP stream task running");

  for (;;) {
    size_t bytes_read = 0;
    esp_err_t err = i2s_channel_read(self->rx_handle_, buf, self->buffer_size_,
                                     &bytes_read, pdMS_TO_TICKS(100));

    if (err == ESP_OK && bytes_read > 0) {
      sendto(sock, buf, bytes_read, 0,
             (struct sockaddr*) &dest_addr, sizeof(dest_addr));
    }
    // ESP_ERR_TIMEOUT is normal — just continue
  }
}

}  // namespace i2s_mic_stream_sensor
}  // namespace esphome
```

---

## ESPHome YAML

```yaml
substitutions:
  ledfx_ip: "192.168.1.XX"

esphome:
  name: esphome-ledfx-microphone
  friendly_name: LedFx microphone

esp32:
  board: esp32dev
  framework:
    type: esp-idf
    advanced:
      minimum_chip_revision: "3.0"  # suppresses warning on rev3 chips
      sram1_as_iram: true            # +40KB IRAM if bootloader supports it

logger:
  level: INFO

api:
  encryption:
    key: !secret api_encryption_key

ota:
  - platform: esphome
    password: !secret ota_password

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password

external_components:
  - source:
      type: local
      path: components

i2s_mic_stream_sensor:
  sck_pin: 21
  ws_pin: 5
  sd_pin: 26
  target_ip: ${ledfx_ip}
  target_port: 12345
  sample_rate: 48000
  buffer_size: 1024
```

---

## Server side — Nestor Docker stack

### Architecture

LedFx runs its own internal PulseAudio daemon (server mode). The PA socket is
exposed at `/home/ledfx/.config/pulse/pulseaudio.socket` inside the container,
bind-mounted to `./ledfx/volumes/pulse` on the host.

`ledfx-audio-bridge` receives UDP from the ESP32 and writes it into the PA
socket using `socat | pacat`.

**Why not ffmpeg?** `linuxserver/ffmpeg` is not compiled with
`--enable-libpulse` — it has no PulseAudio output support. `pacat` from
`pulseaudio-utils` is the correct tool. It runs in a minimal Alpine container.

PulseAudio handles resampling internally:
```
s32le mono 48000 Hz  →  PulseAudio  →  s16le 2ch 44100Hz  (LedFx internal sink)
```

### Directory structure on Nestor

```
docker/
├── ledfx/
│   └── volumes/
│       ├── pulse/          # PA socket — MUST be owned by 1000:1000
│       └── ledfx-config/
├── ledfx-audio-bridge/
│   └── images/
│       └── Dockerfile
└── docker-compose.yml
```

### `docker/ledfx-audio-bridge/images/Dockerfile`

```dockerfile
FROM alpine:latest
RUN apk add --no-cache pulseaudio-utils socat
```

### `docker-compose.yml`

```yaml
services:

  ledfx:
    container_name: ledfx
    image: ghcr.io/ledfx/ledfx:latest
    ports:
      - 8889:8888
    restart: unless-stopped
    volumes:
      - ./ledfx/volumes/pulse:/home/ledfx/.config/pulse
      - ./ledfx/volumes/ledfx-config:/home/ledfx/ledfx-config

  ledfx-audio-bridge:
    build:
      context: ./ledfx-audio-bridge/images
    container_name: ledfx-audio-bridge
    restart: unless-stopped
    network_mode: host
    volumes:
      - ./ledfx/volumes/pulse:/run/pulse
    environment:
      - PULSE_SERVER=unix:/run/pulse/pulseaudio.socket
    command:
      - sh
      - -c
      - "until [ -S /run/pulse/pulseaudio.socket ]; do sleep 1; done && socat UDP-LISTEN:12345,fork STDOUT | pacat --format=s32le --rate=48000 --channels=1 --latency-msec=50"
    depends_on:
      - ledfx
```

The `until` loop waits for the PA socket to exist before starting — no
arbitrary sleep needed.

### First-time setup

```bash
sudo chown -R 1000:1000 ./docker/ledfx/volumes/pulse/
cd docker
docker compose build ledfx-audio-bridge
docker compose up -d ledfx ledfx-audio-bridge
```

### LedFx audio device

In LedFx Settings → Audio:
- Select **pulse** as the audio device
- Set **MIN VOLUME** to **0.25** to suppress background noise from the INMP441

---

## Constraints and pitfalls

### Do NOT do this

- ❌ Do not use ESPHome's native `microphone: platform: i2s_audio` — `on_data`
  never fires on ESP32 DevKit + esp-idf 2025 (confirmed open bug)
- ❌ Do not use the deprecated esp-idf v4 I2S API (`i2s_driver_install`,
  `i2s_read`) — use `i2s_channel_*` (v5)
- ❌ Do not declare `rx_handle_` as `void*` — declare as `i2s_chan_handle_t`
  directly in the header with `#include <driver/i2s_std.h>`
- ❌ Do not create the UDP socket in `setup()` — lwIP not yet initialized →
  `xQueueSemaphoreTake` assert crash
- ❌ Do not call `esp_task_wdt_add()` early in `stream_task()` — same crash
- ❌ Do not use `linuxserver/ffmpeg` for PulseAudio output — no libpulse
- ❌ Do not forget `include_builtin_idf_component("esp_driver_i2s")` in
  `__init__.py` — without it, `i2s_new_channel` etc. are undefined at link time
- ❌ Do not allocate the audio buffer inside the loop

### Must verify

- ✅ `slot_mask = I2S_STD_SLOT_LEFT` — INMP441 L/R wired to GND = left channel
- ✅ `I2S_GPIO_UNUSED` for MCLK and DOUT (not wired)
- ✅ `I2S_NUM_AUTO` — lets esp-idf pick a free I2S port
- ✅ `docker/ledfx/volumes/pulse/` owned by `1000:1000` before first start

---

## Validation

### Check audio data from ESP32

```bash
nc -u -l -p 12345 | xxd | head -5
```
Expect non-zero bytes when speaking near the microphone.

### Check PulseAudio

```bash
docker exec -it ledfx pactl list short sink-inputs
# Expect: N  0  M  protocol-native.c  s32le 1ch 48000Hz

docker exec -it ledfx pactl list short source-outputs
# Expect: N  0  M  protocol-native.c  float32le 1ch 44100Hz  RUNNING
```