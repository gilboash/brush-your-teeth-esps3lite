# Technical guide

Everything you need to build, flash, configure and test the timer. For what it is and what it does, see the
[README](../README.md). For Home Assistant (topics, entities, dashboard, automations), see
[home-assistant.md](home-assistant.md).

## Hardware and toolchain

- **M5Stack CoreS3 Lite** (ESP32-S3, 16 MB flash, quad PSRAM, 320×240 touch screen, GC0308 camera,
  LTR-553 proximity/light sensor, BM8563 RTC, 200 mAh battery). No SD card is needed; storage is LittleFS.
- **PlatformIO**, platform `pioarduino` (Arduino 3.x / IDF 5.5), board `m5stack-cores3`, `qio_qspi` PSRAM.
- Libraries: M5Unified / M5GFX, ArduinoJson 7, PubSubClient.
- Use the PlatformIO inside `~/.platformio/penv`, not whichever `pio` is on your PATH (an old one will
  uninstall the platform):

```sh
PIO=~/.platformio/penv/bin/pio
```

## Build / flash

**First flash and recovery: USB.** The port is found by the CoreS3's USB serial number (set it in
`tools/pick_port.py`, `tools/devctl.py` and `platformio.ini`, since the one in the repo is the author's
board; this keeps a second ESP32 on the same Mac from ever being flashed by mistake).

```sh
$PIO run -t upload          # firmware
$PIO run -t uploadfs        # data/ folder -> LittleFS (config, audio, images)
$PIO device monitor
```

**Normal updates: over the air**, once the device is mounted:

```sh
$PIO run -e ota -t upload      # firmware over Wi-Fi to brushtimer.local
$PIO run -e ota -t uploadfs    # data/ (config, audio, names) over Wi-Fi
```

The OTA password is `ota_password` in `secrets.ini` and in `data/config.json`; keep them equal.
Both OTA uploads and `netctl.py` **refuse to run while the device is in use** (not idle, or movement in the
last 60 s), because an OTA reboots it. Override with `OTA_FORCE=1` / `--force`.

## Configuration

Copy `data/config.example.json` → `data/config.json` and `secrets.example.ini` → `secrets.ini`, then fill in
Wi-Fi, MQTT, kids and an OTA password. Both are git-ignored. The device stays usable with no config, no
assets and no network.

| key | meaning |
|---|---|
| `kids[]` | `id` (ascii slug), `name`, optional `say` (name with nikud, for the voice line), `color` `#RRGGBB`, `avatar` = bear/bunny/cat/frog/owl, optional `brush_seconds` for this kid |
| `brush_seconds` | default total brushing time, split into 4 equal zones (80 = 4 × 20 s) |
| `prepare_seconds` | "get ready" countdown before the timer starts (0 = none) |
| `times` | brushing windows: `morning_start`–`morning_end` (04:00–11:00) and `evening_start`–`evening_end` (17:00–23:30). Outside both, a session can only earn the daily bonus star. A day runs from `morning_start` to `morning_start` |
| `timezone` | POSIX TZ, e.g. Israel: `IST-2IDT,M3.4.4/26,M10.5.0` |
| `wifi`, `mqtt` | leave `wifi.ssid` empty to run fully offline |
| `snapshot` | `enabled`, `at_seconds`: one camera photo this far into a session, sent to HA |
| `idle_dim_seconds`, `idle_off_seconds`, `done_return_seconds` | screen dim / off / return-from-done timing (on battery the saver mode uses shorter values) |
| `volume`, `brightness`, `brightness_dim`, `proximity_threshold` | 0–255; 0 volume is a hard mute |
| `hostname`, `ota_password` | `brushtimer` → `brushtimer.local` |

Once a kid is edited from Home Assistant, the kid list moves to the device's NVS (it survives OTA and
`uploadfs`) and `kids[]` in the file is only the initial seed. See
[home-assistant.md](home-assistant.md#managing-kids-from-home-assistant).

## Stars, streaks and the week

Implemented in `src/stats.cpp`; stored per kid in NVS (`stats` namespace, key `k_<id>`).

- A **slot** is one brushing opportunity: `logicalDay * 2 + (evening ? 1 : 0)`. The logical day starts at
  `morning_start`, so brushing at 00:30 belongs to the previous day's evening.
- Brushing in the morning window credits the morning slot, in the evening window the evening slot, and
  one more session per day (any time) credits the **bonus**. After that, a completed session earns nothing
  (`credit: none`) but is still celebrated and still reported to HA.
- **Stars** shown anywhere = this week's. The week starts Sunday at `morning_start`; the finished week is
  kept as `last_week`. Maximum per week: 7 × 3 = 21.
- **Streak** = consecutive slots with a brush. A slot only counts if it's done inside its window, and the
  streak reads 0 as soon as a window closes unbrushed.
- The v1 record (before weekly stars) is migrated in place on first boot.

## Assets (all optional; missing sounds fall back to beeps)

WAV, 16-bit mono, 16–22 kHz, all preloaded into PSRAM at boot (5 MB budget), so keep music loops short
(20–30 s ≈ 1 MB at 22 kHz).

```
data/audio/music/*.wav            random loop while brushing; music/<kid id>.wav = that kid's track
data/audio/voice/start.wav        "Let's brush! Top left first"
data/audio/voice/prepare.wav      "Get ready"
data/audio/voice/zone_1..4.wav    played when entering each zone
data/audio/voice/done.wav
data/audio/voice/remind.wav       HA reminder
data/audio/voice/kidname_<id>.wav
data/audio/sfx/chime|pop|fanfare|tap.wav
data/img/<id>.png                 avatar override (drawn into 128×128)
```

Convert with `ffmpeg -i in.mp3 -ac 1 -ar 22050 -sample_fmt s16 out.wav`. Voice, music and sound files are
git-ignored (generated, or yours); to use a parent's recordings, drop WAVs with the same names into
`data/audio/voice/`.

## Hebrew text, voice and sounds: `tools/gen_assets.py`

The firmware can't shape right-to-left text on its own, so Hebrew is prepared on the Mac:

- fixed UI labels are rendered to alpha masks and compiled into `src/he_labels.h`;
- kid names are drawn on the device from an embedded Hebrew + Latin VLW font (`src/he_font.h`), after RTL
  reordering, so any name typed in Home Assistant works immediately;
- placeholder voice lines use the macOS voice *Carmit*, plus a music loop and sound effects.

```sh
python3 tools/gen_assets.py && $PIO run -t uploadfs   # also `run -t upload` if labels or the font changed
```

## Controls

- **Idle:** clock plus each kid's morning/evening status and streak. Motion in front of the camera, the
  lights switching on, or a hand near the proximity sensor wakes the screen (only a tap starts a session).
  Dim and off timing is in the config. Tap → pick a kid.
- **Get ready / Brushing:** the red **X** (top right) cancels immediately, so does holding 1.5 s. Elsewhere,
  a tap starts early (get ready) or pauses / resumes (brushing). A pause longer than 3 min aborts.
  Cancelled sessions shorter than 10 s aren't reported.
- **Done:** star, confetti, streak, this week's stars. A bonus banner or a grey "enough stars today" star past
  the cap. Back to idle after 20 s or a tap.
- **Settings:** hold 1.5 s on idle → status, volume, test sound.

## Power

The device is meant to be on USB. On battery (VBUS < 4 V) it switches to a **saver mode**: Wi-Fi modem sleep,
backlight dims at 10 s and goes off at 30 s, camera motion checks every 1.5 s, and a deep-idle mode with the
screen off pauses motion detection and drops the CPU to 80 MHz. Everything reverts on USB. Measured drain
before the saver was about 40 % per hour on the 200 mAh cell.

## Local status page

`http://<hostname>.local/` is a read-only page served by the net task (`WebServer` on port 80): one card per
kid plus device health, refreshed every 15 s. JSON at `/api/state`, profile photos at `/avatar/<id>.jpg`.
It reads what the net task already holds for MQTT, so nothing extra is stored. Requests from outside the home
network get a 403: allowed are private IPv4, IPv6 link-local and ULA, and the device's own public-IPv6 /64.
The network console (below) uses the same check. OTA is separate and password protected. `WiFi.enableIPv6()`
is on so `.local` resolves quickly on Apple devices.

## Testing without touching the kids

**USB serial:** `tools/devctl.py`. **Over the network:** `tools/netctl.py` (TCP `brushtimer.local:2323`, first
line = the OTA password). Both take the same commands:

| command | what it does |
|---|---|
| `tap X Y`, `hold`, `wave` | inject a touch / long press / proximity wave |
| `skip SECONDS` | jump the brushing timer forward |
| `time EPOCH`, `now` | set the clock (`now` = from the Mac) |
| `vol N` | volume, 0 = mute |
| `state`, `stats`, `kids` | print state / per-kid stats / kid list |
| `shot FILE.png` | screenshot of the 320×240 canvas |
| `remind K`, `snappub K`, `snap`, `photo K` | reminder, send a camera snapshot to MQTT, dump a JPEG, take a profile photo |
| `addkid NAME`, `rmkid K`, `kidsreset` | kid management, same as HA |
| `brushtime K SECONDS` | per-kid brush time, same as the HA slider |
| `resetstats` | wipe all stars and streaks |
| `demo on` / `demo off` | sample kids and numbers for screenshots (below) |
| `demo done KID CREDIT` | show the done screen (credit 0 none, 1 star, 2 bonus) |

```sh
python3 tools/devctl.py now state "tap 160 120" shot idle.png
```

Opening the USB port resets the board on macOS; the tool waits for boot. The network tool refuses to touch a
device that's in use unless you pass `--force`.

**Demo mode** is how the README screenshots were made. `demo on` swaps in made-up kids, avatars and numbers
**in RAM only**: nothing is saved, nothing is sent to Home Assistant (state sync, session events and camera
snapshots are all off), finishing a session records nothing, and it switches itself off after 3 min or when
any command arrives from HA. Do `vol 0` first so it stays quiet.

## Code map

| file | what's in it |
|---|---|
| `src/main.cpp` | state machine (idle / select / prepare / brushing / done / settings / photo), inputs, console commands, HA command handling, power modes |
| `src/ui.cpp` | all drawing to a 320×240 PSRAM canvas |
| `src/audio.cpp` | speaker channels, voice queue, mute guard |
| `src/stats.cpp` | clock, slots, streaks, weekly stars (NVS) |
| `src/kids.cpp` | kid list editing and persistence |
| `src/net.cpp`, `src/web_page.h` | Wi-Fi / MQTT task on core 0, HA discovery, OTA, status page |
| `src/camera.cpp` | GC0308: motion detection, session snapshot, profile photo |
| `src/proximity.cpp` | LTR-553 wave detection and ambient-light wake |
| `src/config.cpp` | JSON config |
| `src/he_labels.h`, `src/he_font.h` | generated Hebrew labels and font |
| `tools/` | `gen_assets.py`, `devctl.py`, `netctl.py`, `pick_port.py` |
| `ha/` | dashboard, automations, helpers for Home Assistant |
