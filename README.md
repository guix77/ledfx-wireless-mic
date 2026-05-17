# ledfx-wireless-mic

Stream live audio from an **INMP441 microphone** on an **ESP32** to **LedFx**
running in Docker with the official image.

```
INMP441 → I2S → ESP32 → UDP → socat → pacat → PulseAudio → LedFx FFT → LEDs
```

As a bonus, you get a configurable sound detector for Home Assistant.

![ledfx-wireless-mic](docs/images/closed.jpeg)

---

## Why this exists

Despite the incredible progress in LedFx + Sendspin, hardware remains the simplest, most
reliable and most versatile solution. Here, a $3 ESP32 and a $2 INMP441 wired
together give you an entirely independent wireless microphone for LedFx.

The native ESPHome microphone component appears to be broken on our setup on ESP32 with esp-idf. Here, we are using a custom component that runs in parallel on core 1, directly on FreeRTOS. The streaming runs entirely outside the ESPHome event loop — effectively an esp-idf firmware using ESPHome for Wi-Fi, OTA and HA integration.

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
> warning at boot. You could probably use GPIO25 instead (untested).

### 3D printed case

With my MH ET LIVE ESP32DevKIT this [case](https://www.printables.com/model/1145922-esp32-enclosure-with-inmp441-mounting-for-wled-set) works perfectly.

![Inside the case](docs/images/hardware.jpeg)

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

Copy [ledfx_wireless_mic](/esphome/components/ledfx_wireless_mic) into your ESPHome components/ folder, then create a new device using [ledfx-wireless-mic.yaml](/esphome/ledfx-wireless-mic.yaml).

---

## Server setup

LedFx runs its own internal PulseAudio daemon and exposes the socket at
`/home/ledfx/.config/pulse/pulseaudio.socket`. The `ledfx-wireless-mic-bridge`
container receives UDP from the ESP32 and pipes it into that socket using
`socat | pacat`.

### 1. Create the pulse directory with correct ownership

```bash
mkdir -p ./docker/ledfx/volumes/pulse
sudo chown -R 1000:1000 ./docker/ledfx/volumes/pulse
```

### 2. [`docker/docker-compose.yml`](docker/docker-compose.yml)

### 3. Build and start

```bash
cd docker
docker compose build ledfx-wireless-mic-bridge
docker compose up -d ledfx ledfx-wireless-mic-bridge
```

### 4. LedFx audio settings

In LedFx → Settings → Audio:
- **Audio device**: `pulse`
- **MIN VOLUME**: `0.25` (suppresses INMP441 background noise ; you'll probably have to find the best value for you)

---

## Troubleshooting

**Check UDP packets are arriving (the ledfx-wireless-mic-bridge needs to be down to check this):**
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

## License

MIT