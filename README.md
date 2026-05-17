# esphome-ledfx-microphone

Stream live audio from an **INMP441 microphone** on an **ESP32** to **LedFx**
running in Docker, using ESPHome as the firmware framework.

```
INMP441 → I2S → ESP32 → UDP → socat → pacat → PulseAudio → LedFx FFT → LEDs
```

---

## Why this exists

Despite the incredible progress in open-source audio/LED ecosystems — Music
Assistant, Snapcast, LedFx and others — hardware remains the simplest, most
reliable and most **versatile** solution. A $3 ESP32 and a $2 INMP441 wired
together give you a wireless microphone that works with any network setup, any
server, any Docker configuration, without drivers or OS audio subsystem
headaches.

This repo provides the missing piece: a working ESPHome component to stream
I2S audio over UDP, since the native ESPHome microphone component is currently
broken on ESP32 with esp-idf.

---

## Hardware

- ESP32 DevKit (`esp32dev`)
- INMP441 I2S MEMS microphone

### Wiring

| INMP441 | ESP32  | Role  |
|---------|--------|-------|
| VDD     | 3V3    | Power |
| GND     | GND    | Ground |
| L/R     | GND    | Left channel select |
| SCK     | GPIO21 | BCLK |
| WS      | GPIO5  | LRCLK |
| SD      | GPIO26 | DIN |

> GPIO5 is a strapping pin — it works fine for I2S but ESPHome will print a
> warning at boot.

---

## Requirements

- ESPHome (tested with 2026.4.x)
- esp-idf framework (not Arduino)
- Docker + Docker Compose on the receiving server
- LedFx (`ghcr.io/ledfx/ledfx:latest`)

---

## Repository structure

```
esphome/
├── components/
│   └── ledfx_wireless_mic/     # ESPHome external component
│       ├── __init__.py
│       ├── ledfx_wireless_mic.h
│       └── ledfx_wireless_mic.cpp
└── ledfx-wireless-mic.yaml

docker/
├── ledfx-wireless-mic-bridge/
│   └── images/
│       └── Dockerfile      # Alpine + pulseaudio-utils + socat
└── docker-compose.yml
```

---

## ESP32 setup

### 1. Clone or copy `esphome/components/` next to your ESPHome YAML

### 2. ESPHome YAML

```yaml
substitutions:
  ledfx_ip: "192.168.1.XX"   # IP of your LedFx server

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

ledfx_wireless_mic:
  sck_pin: 21
  ws_pin: 5
  sd_pin: 26
  target_ip: ${ledfx_ip}
  target_port: 12345
  sample_rate: 48000
  buffer_size: 1024
```

---

## Server setup

LedFx runs its own internal PulseAudio daemon and exposes the socket at
`/home/ledfx/.config/pulse/pulseaudio.socket`. The `ledfx-wireless-mic-bridge`
container receives UDP from the ESP32 and pipes it into that socket using
`socat | pacat`.

> **Why not ffmpeg?** `linuxserver/ffmpeg` is not compiled with
> `--enable-libpulse` and cannot output to PulseAudio. `pacat` from
> `pulseaudio-utils` is the correct tool here.

### 1. Create the pulse directory with correct ownership

```bash
mkdir -p ./docker/ledfx/volumes/pulse
sudo chown -R 1000:1000 ./docker/ledfx/volumes/pulse
```

### 2. `docker-compose.yml`

```yaml
services:

  ledfx:
    container_name: ledfx
    image: ghcr.io/ledfx/ledfx:latest
    ports:
      - 8888:8888
    restart: unless-stopped
    volumes:
      - ./ledfx/volumes/pulse:/home/ledfx/.config/pulse
      - ./ledfx/volumes/ledfx-config:/home/ledfx/ledfx-config

  ledfx-wireless-mic-bridge:
    build:
      context: ./ledfx-wireless-mic-bridge/images
    container_name: ledfx-wireless-mic-bridge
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
    healthcheck:
      test: ["CMD-SHELL", "pgrep socat > /dev/null && pgrep pacat > /dev/null"]
      interval: 30s
      timeout: 5s
      retries: 3
      start_period: 10s
    depends_on:
      - ledfx
```

### 3. Build and start

```bash
cd docker
docker compose build ledfx-wireless-mic-bridge
docker compose up -d ledfx ledfx-wireless-mic-bridge
```

### 4. LedFx audio settings

In LedFx → Settings → Audio:
- **Audio device**: `pulse`
- **MIN VOLUME**: `0.25` (suppresses INMP441 background noise)

---

## Verification

**Check UDP packets are arriving:**
```bash
nc -u -l -p 12345 | xxd | head -5
```
Expect non-zero bytes when speaking near the microphone.

**Check PulseAudio sink input:**
```bash
docker exec -it ledfx pactl list short sink-inputs
# s32le 1ch 48000Hz
```

---

## Audio format

| Stage | Format |
|-------|--------|
| ESP32 → UDP | `s32le` mono 48000 Hz |
| PulseAudio internal | `s16le` stereo 44100 Hz |

PulseAudio handles resampling and channel conversion automatically.

---

## Known limitations

- GPIO5 (WS pin) is a strapping pin — produces a harmless boot warning
- UDP is fire-and-forget: packet loss during Wi-Fi congestion = brief silence,
  invisible on LED effects

---

## License

MIT