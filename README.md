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
│       ├── Dockerfile      # Alpine + Bash + pulseaudio-utils + socat
│       └── bridge.sh       # Process supervision and bounded error logging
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

The bridge entrypoint waits for a successful PulseAudio connection, then runs
`socat -d0 UDP-LISTEN:12345,fork STDOUT` and `pacat` with a kernel FIFO between
them. The PCM format and `--latency-msec=50` are unchanged. If either process
exits, it records the process and exit status, stops both process groups
(including socat's forked workers), waits three seconds, and exits with an
error. Docker's `restart: unless-stopped` policy then restarts the container.
During a PulseAudio outage it retries quietly every two seconds, with a
five-second timeout on each connection attempt.

The healthcheck reports process presence; an `unhealthy` status alone does not
restart a Docker Compose container. The entrypoint handles process exits, not
stalled audio when all processes remain alive. `init: true` reaps orphaned
workers and forwards stop signals.

Normal packet reception produces no logs: socat uses `-d0` and pacat is not
verbose. Before sending stderr to Docker, each tool's error output is capped
at five lines per 60-second window (1 KB per line), with rate-limit notices
and suppression counts. Lifecycle events and child exit codes remain visible.
This also bounds error storms during failures. As a secondary safety net, the
bridge explicitly uses Docker's `local` logging driver with three files of
2 MB each, rather than inheriting the host logging driver. No PCM dumps are
enabled.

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

When upgrading an existing deployment, copy both `Dockerfile` and `bridge.sh`
from `docker/ledfx-wireless-mic-bridge/images/` into its build directory. Remove
the bridge's old Compose `command:` override, add `init: true` and the `logging:`
block from the example, and retain your existing LedFx healthcheck and
`depends_on: ledfx: condition: service_healthy` if configured. Rebuild and
recreate only the bridge (a restart alone does not apply the new image or log
configuration):

```bash
docker compose config --quiet
docker compose up -d --build --no-deps --force-recreate ledfx-wireless-mic-bridge
docker logs --tail 30 ledfx-wireless-mic-bridge
```

### 4. LedFx audio settings

In LedFx → Settings → Audio:
- **Audio device**: `pulse`
- **MIN VOLUME**: `0.25` (suppresses INMP441 background noise ; you'll probably have to find the best value for you)

---

## Troubleshooting

**Check bridge lifecycle events and process exit codes:**
```bash
docker logs --timestamps --tail 100 ledfx-wireless-mic-bridge
docker inspect --format 'restarts={{.RestartCount}} health={{.State.Health.Status}}' ledfx-wireless-mic-bridge
```

After deploying the new image, test automatic recovery by terminating `pacat`
(this briefly interrupts audio):
```bash
docker exec ledfx-wireless-mic-bridge pkill -TERM -x pacat
```
The logs should record `pacat exited`, the restart counter should increase,
and the PulseAudio sink input should reappear. The healthcheck can take another
30 seconds to report healthy. The same test with `pkill -TERM -x socat` checks
receiver recovery. An ESP32 outage should leave the bridge running and audio
should resume when UDP returns. Test a LedFx restart separately when a longer
audio interruption is acceptable.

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

## Bridge supervision tests

With Python 3 and a local Docker daemon:

```bash
python3 -m unittest discover -s tests -v
```

The tests build the Alpine bridge image and replace the audio tools with
deterministic stand-ins in temporary containers. They cover child failures,
clean child exits, cleanup of forked workers, delayed PulseAudio availability,
container shutdown and Docker restarts. They also send 10,000 UDP datagrams
through the real socat binary to check normal/failure log volume, and inject
50,000 error lines to verify limiting before Docker logging. They do not measure
real audio latency or replace validation against LedFx on the target server.

---

## License

MIT
