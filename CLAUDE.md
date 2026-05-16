# CLAUDE.md — Wireless microphone for LedFx via ESP32

## Goal

Stream live audio from an INMP441 microphone (wired to an ESP32 DevKit) to a
headless server called **Nestor**, so that **LedFx** (running in Docker) can
use it as an audio source to drive LED lighting effects.

The full pipeline is:

```
INMP441 → I2S → ESP32 → UDP (raw PCM) → ffmpeg (Docker) → PulseAudio → LedFx FFT
```

---

## Hardware

- **Board**: ESP32 DevKit (`esp32dev`)
- **Framework**: `esp-idf` (not Arduino)
- **Microphone**: INMP441 (I2S MEMS) — L/R pin wired to GND → left channel

### I2S wiring (already soldered and validated)

| INMP441 pin | ESP32 GPIO | Role       |
|-------------|-----------|------------|
| SCK         | GPIO21    | BCLK       |
| WS          | GPIO5     | LRCLK / WS |
| SD          | GPIO26    | DIN        |
| VDD         | 3V3       | Power      |
| GND         | GND       | Ground     |
| L/R         | GND       | Left channel select |

---

## Audio stream specification

| Parameter   | Value                          |
|-------------|-------------------------------|
| Sample rate | **48000 Hz**                  |
| Bit depth   | **32-bit signed little-endian** (`s32le`) |
| Channels    | **1 (mono, left slot)**       |
| Transport   | **UDP** — raw, no header, fire-and-forget |
| Packet size | **1024 bytes** (256 samples × 4 bytes, ~5.3 ms) |

48000 Hz is chosen over 44100 Hz because it maps to a cleaner integer divisor
in the ESP32 I2S PLL clock tree, giving a more stable clock.

The INMP441 outputs 18–24 bits of useful data inside a 32-bit I2S slot. This
is standard behaviour and has no impact on LedFx FFT or LED visualisation.

UDP packet loss (Wi-Fi) means a few ms of silence — completely invisible on
LED effects. No sequence numbers or headers are needed; they would break the
raw `s32le` format expected by ffmpeg.

---

## What to build: ESPHome external component `i2s_udp_stream`

ESPHome's native `microphone: platform: i2s_audio` component is broken on
ESP32 DevKit + esp-idf in 2025 (`on_data` callback never fires, confirmed open
bug). The solution is a custom external component that calls the esp-idf I2S
API directly.

### File structure

```
components/
└── i2s_udp_stream/
    ├── __init__.py        # ESPHome config schema + code generation
    ├── i2s_udp_stream.h   # C++ class declaration
    └── i2s_udp_stream.cpp # Implementation
```

---

### `__init__.py` — ESPHome schema

```python
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

i2s_udp_ns = cg.esphome_ns.namespace("i2s_udp")
I2SUdpStream = i2s_udp_ns.class_("I2SUdpStream", cg.Component)

CONFIG_SCHEMA = cv.Schema({
    cv.GenerateID(): cv.declare_id(I2SUdpStream),
    cv.Required("sck_pin"):                          cv.positive_int,
    cv.Required("ws_pin"):                           cv.positive_int,
    cv.Required("sd_pin"):                           cv.positive_int,
    cv.Required("target_ip"):                        cv.string,
    cv.Optional("target_port",  default=12345):      cv.port,
    cv.Optional("sample_rate",  default=48000):      cv.positive_int,
    cv.Optional("buffer_size",  default=1024):       cv.positive_int,
}).extend(cv.COMPONENT_SCHEMA)

async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_pins(config["sck_pin"], config["ws_pin"], config["sd_pin"]))
    cg.add(var.set_target(config["target_ip"], config["target_port"]))
    cg.add(var.set_sample_rate(config["sample_rate"]))
    cg.add(var.set_buffer_size(config["buffer_size"]))
```

---

### `i2s_udp_stream.h` — Class declaration

`I2SUdpStream` inherits from `esphome::Component`.

Private members:
- `int sck_`, `ws_`, `sd_` — GPIO pins
- `std::string ip_` — UDP destination IP
- `uint16_t port_` — UDP destination port
- `uint32_t sample_rate_`
- `size_t buffer_size_` — bytes per UDP packet
- `i2s_chan_handle_t rx_handle_` — esp-idf v5 I2S channel handle
- `int sock_` — POSIX UDP socket
- `struct sockaddr_in dest_addr_` — destination address

Public methods:
- `set_pins(int sck, int ws, int sd)`
- `set_target(const std::string& ip, uint16_t port)`
- `set_sample_rate(uint32_t sr)`
- `set_buffer_size(size_t sz)`
- `void setup() override`
- `void loop() override`
- `float get_setup_priority() const override` → `setup_priority::DATA`

Private static method:
- `static void stream_task(void* arg)` — dedicated FreeRTOS task

---

### `i2s_udp_stream.cpp` — Implementation

#### Required includes

```cpp
#include <driver/i2s_std.h>
#include <driver/i2s_types.h>
#include <lwip/sockets.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_task_wdt.h>
#include "esphome/core/log.h"

static const char* TAG = "i2s_udp";
```

#### `setup()`

1. **Init I2S channel** using the esp-idf v5 API (not the deprecated v4 `i2s_driver_install`):

```cpp
i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
chan_cfg.dma_desc_num  = 8;
chan_cfg.dma_frame_num = 256;
ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, nullptr, &rx_handle_));
```

2. **Configure Philips standard mode, 32-bit mono, left slot**:

```cpp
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
    .invert_flags = { .mclk_inv=false, .bclk_inv=false, .ws_inv=false },
  },
};
// INMP441 L/R → GND means left channel
std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;

ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx_handle_, &std_cfg));
ESP_ERROR_CHECK(i2s_channel_enable(rx_handle_));
```

3. **Create UDP socket**:

```cpp
sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
dest_addr_.sin_family = AF_INET;
dest_addr_.sin_port   = htons(port_);
inet_aton(ip_.c_str(), &dest_addr_.sin_addr);
```

4. **Spawn dedicated FreeRTOS task** (8192 bytes stack — required for I2S DMA + lwIP + sendto):

```cpp
xTaskCreate(stream_task, "i2s_udp", 8192, this, 5, nullptr);
ESP_LOGI(TAG, "Streaming audio to %s:%d at %u Hz", ip_.c_str(), port_, sample_rate_);
```

#### `stream_task(void* arg)`

Buffer allocated **once** before the loop. Watchdog registered on this task to
catch any I2S driver hang (timeout 5 s → clean reboot):

```cpp
void I2SUdpStream::stream_task(void* arg) {
  auto* self = static_cast<I2SUdpStream*>(arg);

  esp_task_wdt_add(nullptr);  // register this task with the watchdog

  int32_t* buf = static_cast<int32_t*>(malloc(self->buffer_size_));

  for (;;) {
    esp_task_wdt_reset();  // feed the watchdog every iteration

    size_t bytes_read = 0;
    esp_err_t err = i2s_channel_read(self->rx_handle_, buf, self->buffer_size_,
                                     &bytes_read, pdMS_TO_TICKS(100));

    if (err == ESP_OK && bytes_read > 0) {
      sendto(self->sock_, buf, bytes_read, 0,
             (struct sockaddr*) &self->dest_addr_, sizeof(self->dest_addr_));
    }
    // ESP_ERR_TIMEOUT is normal when no data yet — just continue
  }
}
```

> **Wi-Fi resilience**: the UDP socket stays valid across short Wi-Fi drops.
> `sendto` fails silently during the outage and resumes automatically.
> ESPHome handles Wi-Fi reconnection natively — no extra logic needed in the task.

#### `loop()`

Empty — all work happens in `stream_task`.

---

## ESPHome YAML

```yaml
substitutions:
  nestor_ip: "192.168.1.XX"

esphome:
  name: esphome-microphone
  friendly_name: LedFx microphone

esp32:
  board: esp32dev
  framework:
    type: esp-idf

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

i2s_udp_stream:
  sck_pin: 21
  ws_pin: 5
  sd_pin: 26
  target_ip: ${nestor_ip}
  target_port: 12345
  sample_rate: 48000
  buffer_size: 1024
```

---

## Server side — Nestor Docker stack

The LedFx container runs in PulseAudio **server mode**: it starts its own PA
daemon and exposes the socket at `/home/ledfx/.config/pulse/pulseaudio.socket`
inside the container. This directory is bind-mounted to the host at
`./ledfx/volumes/pulse`, which is also mounted into the `ledfx-audio-bridge`
container (at a different internal path). Both containers therefore share the
same physical socket file.

The audio format conversion done by ffmpeg:
```
ESP32 UDP  →  s32le mono 48000 Hz  →  ffmpeg  →  s16le stereo 44100 Hz  →  PulseAudio LedFx
```
This matches the LedFx internal PulseAudio sink exactly (`s16le 2ch 44100Hz`
as reported by `pactl list short sinks` inside the container).

```yaml
# docker-compose.yml (relevant excerpt)
services:

  ledfx:
    container_name: ledfx
    image: ghcr.io/ledfx/ledfx:latest
    environment:
      - HOST=192.168.1.50
    ports:
      - 8889:8888
    healthcheck:
      test: ["CMD-SHELL", "curl -f http://127.0.0.1:8888/api/info || exit 1"]
      interval: 5m
      timeout: 10s
      retries: 3
      start_period: 60s
    restart: unless-stopped
    volumes:
      - ./ledfx/volumes/pulse:/home/ledfx/.config/pulse   # PA server socket
      - ./ledfx/volumes/ledfx-config:/home/ledfx/ledfx-config

  ledfx-audio-bridge:
    image: linuxserver/ffmpeg:latest
    container_name: ledfx-audio-bridge
    restart: unless-stopped
    network_mode: host
    environment:
      - PULSE_SERVER=unix:/run/pulse/pulseaudio.socket
    volumes:
      - ./ledfx/volumes/pulse:/run/pulse                   # same host dir, different mount point
    command: >
      ffmpeg
        -hide_banner -loglevel warning
        -f s32le -ac 1 -ar 48000
        -i udp://0.0.0.0:12345?listen
        -f pulse -ac 2 -ar 44100
        -name "esp32-mic"
        "ESP32 Microphone"
    depends_on:
      ledfx:
        condition: service_healthy
```

The raw UDP stream format sent by the ESP32:
- `s32le` — signed 32-bit little-endian PCM
- 1 channel (mono, left slot)
- 48000 Hz
- 1024-byte packets, no header

---

## Constraints and pitfalls

### Do NOT do this

- ❌ Do not use ESPHome's native `microphone: platform: i2s_audio` — broken on ESP32 DevKit + esp-idf in 2025, `on_data` never fires (confirmed open bug)
- ❌ Do not use the deprecated esp-idf v4 I2S API (`i2s_driver_install`, `i2s_read`) — use `i2s_channel_*` (v5)
- ❌ Do not call `delay()` or `vTaskDelay()` in `setup()` or `loop()`
- ❌ Do not allocate the audio buffer inside the loop
- ❌ Do not add a binary header to UDP packets — it breaks `ffmpeg -f s32le` which expects raw samples with no framing

### Must verify

- ✅ `slot_mask = I2S_STD_SLOT_LEFT` — mandatory because INMP441 L/R pin is wired to GND
- ✅ `I2S_GPIO_UNUSED` for MCLK and DOUT (not wired)
- ✅ `ESP_ERROR_CHECK()` on every I2S esp-idf call
- ✅ `ESP_LOGI` at init to confirm target IP, port, and sample rate in logs
- ✅ Watchdog timeout must be greater than the `pdMS_TO_TICKS(100)` read timeout to avoid false positives

---

## Expected validation

After OTA flash, ESPHome logs should show:
```
[I][i2s_udp:setup]: Streaming audio to 192.168.1.XX:12345 at 48000 Hz
```

On Nestor, verify UDP packets are arriving:
```bash
tcpdump -i any udp port 12345
```
Expected rate: ~47 packets/second (48000 Hz / 256 samples per packet).

To verify ffmpeg → PulseAudio injection independently:
```bash
docker exec -it ledfx-audio-bridge ffmpeg -formats 2>&1 | grep pulse
```