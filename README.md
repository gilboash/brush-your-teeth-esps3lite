# Kids Toothbrush Timer — M5Stack CoreS3 Lite

Brushing timer: 10 s "get ready" countdown, then 1:20 of brushing in 4 zones × 20 s (`prepare_seconds`, `brush_seconds`; brush time can be set per kid), an X to cancel, max 3 stars a day (morning, evening, bonus) counted per week, plaque monsters that pop, music, voice prompts,
stars + streaks, and Home Assistant via MQTT discovery.


**Status page:** `http://brushtimer.local/` (home network only) shows each kid's today / streak /
this week's stars / last week / brush time, plus battery and connection. It's read-only and built from
what the device already knows. History, snapshots and automations stay in Home Assistant.
Requests from outside the home network (public IPv6) get a 403, and so does the network console.
## Build / flash

**Over the air (normal, once mounted):**
```sh
PIO=~/.platformio/penv/bin/pio
$PIO run -e ota -t upload      # firmware over Wi-Fi to brushtimer.local
$PIO run -e ota -t uploadfs    # data/ (config, audio, names) over Wi-Fi
```
Both `netctl.py` and OTA uploads refuse to run while the device is in use (not idle, or
movement in the last 60 s), since an OTA reboots it; override with `--force` / `OTA_FORCE=1`.
OTA password is in `secrets.ini` (and `ota_password` in data/config.json; keep them equal).
Remote test console: TCP `brushtimer.local:2323`, first line = OTA password, then the same
commands as over USB serial (`state`, `shot`, `tap X Y`, …).

**USB** (first flash / recovery; the port is found by the CoreS3's USB serial number):

Use the PlatformIO core inside `~/.platformio/penv` (the `pio` on PATH is too old for this platform):

```sh
PIO=~/.platformio/penv/bin/pio
$PIO run -t upload          # firmware
$PIO run -t uploadfs        # data/ folder -> LittleFS (config, audio, images)
$PIO device monitor
```

## Configuration — `data/config.json`
Copy `data/config.example.json` → `data/config.json` and `secrets.example.ini` → `secrets.ini`,
then fill in Wi-Fi, MQTT, kids and an OTA password (both files are git-ignored).

(or `/config.json` on a microSD card; SD is used only if it has a config.json)

| key | meaning |
|---|---|
| `kids[]` | `id` (ascii slug), `name`, `color` `#RRGGBB`, `avatar` = bear/bunny/cat/frog/owl |
| `wifi`, `mqtt` | leave `ssid` empty to run fully offline |
| `timezone` | POSIX TZ, e.g. Israel: `IST-2IDT,M3.4.4/26,M10.5.0` |
| `times` | brushing windows: morning `morning_start`–`morning_end` (04:00–11:00), evening `evening_start`–`evening_end` (17:00–23:30). Outside them a session only earns the daily bonus star |

Device stays fully usable with no config, no assets and no network.

## Assets (all optional — missing sounds fall back to beeps)
WAV, 16-bit mono, 16–22 kHz. All are preloaded into PSRAM at boot (5 MB budget), so keep
music loops short (~20–30 s loops ≈ 1 MB each at 22 kHz).

```
data/audio/music/*.wav            random loop while brushing; music/<kid id>.wav = that kid's track
data/audio/voice/start.wav        "Let's brush! Top left first"
data/audio/voice/zone_1..4.wav    played when entering each zone ("Now the top right!")
data/audio/voice/done.wav
data/audio/voice/remind.wav       HA reminder
data/audio/voice/kidname_<id>.wav
data/audio/sfx/chime|pop|fanfare|tap.wav
data/img/<id>.png                 avatar override (drawn into 128×128)
data/img/<id>_name.png            pre-rendered name (e.g. Hebrew), ≤160×40
```
Convert with: `ffmpeg -i in.mp3 -ac 1 -ar 22050 -sample_fmt s16 out.wav`

## Hebrew text, voice and sounds — `tools/gen_assets.py`
The device can't shape RTL text, so all Hebrew is rendered on the Mac (SF Hebrew Rounded):
fixed UI labels are compiled into `src/he_labels.h`, kid names go to `data/img/<id>_name.a8`.
The same script makes Hebrew placeholder voice lines (macOS voice *Carmit*; optional `"say"`
field per kid with nikud for pronunciation), a music loop and SFX. After changing kids/names:

```sh
python3 tools/gen_assets.py && ~/.platformio/penv/bin/pio run -t uploadfs   # + `run -t upload` if labels changed
```
To use a parent's real recordings, drop WAVs with the same names into `data/audio/voice/`.

## Testing without touching the device — `tools/devctl.py`
Serial commands: `tap X Y`, `hold`, `wave`, `skip SECONDS`, `now` (sync clock from the Mac),
`vol N`, `remind K`, `state`, `stats`, `resetstats`, `shot FILE.png` (screenshot),
`snap` (camera JPEG over serial), `snappub K` (camera snapshot → MQTT for kid K).
```sh
python3 tools/devctl.py now state "tap 160 120" shot idle.png
```
(Opening the port resets the board on macOS; the tool waits for boot.)

## Using it
- **Idle**: clock + each kid's ☀/🌙 status and streak. Movement (camera), lights switching on, or a
  hand near the screen wakes it; it dims after 30 s and turns the backlight off after 2 min
  without movement (`idle_dim_seconds`, `idle_off_seconds`). Tap → pick kid.
- **Get ready / Brushing**: the red **X** (top-right) cancels right away (so does holding 1.5 s). Elsewhere: tap =
  start now (get ready) or pause/resume (brushing). Pause > 3 min aborts.
- **Done**: star (this week's count), confetti, streak. Bonus star / grey "enough stars today" past the daily
  cap of 3. Back to idle after 20 s or tap.
- **Settings**: hold 1.5 s on idle → status (Wi-Fi/MQTT/IP/prox/battery), volume, test.

Streak = consecutive brushing slots (morning, evening, morning…) without a miss.

## Home Assistant (MQTT discovery)
Full details — broker/account setup, every topic, all entities, dashboard and notifications —
are in **[docs/home-assistant.md](docs/home-assistant.md)**; ready-to-paste YAML is in [`ha/`](ha/).
Kids can be added, removed, renamed and given an icon, colour or camera photo from HA.
⚠ A kid added from HA is tracked by the notifications automatically, but the dashboard needs a
column added by hand (Lovelace can't template cards).

Per kid: `binary_sensor` brushed morning/evening, `sensor` streak & stars,
`event` brushing (`completed` / `aborted`, with `duration`), `button` remind.
`image` snapshot: the camera takes one JPEG `snapshot.at_seconds` (default 45 s) into each
session and publishes it retained to `brushtimer/<id>/snapshot` (set `"snapshot": {"enabled": false}` to turn off).
Entity ids are fixed: `binary_sensor.brushtimer_<id>_morning`, `sensor.brushtimer_<id>_streak`,
`image.brushtimer_<id>_snapshot`, etc.
Reminder from an automation: publish the kid id (or empty for everyone) to `brushtimer/cmd/remind`.
Wi-Fi/MQTT run in their own task on core 0; events are queued while offline.

## Code map
`main.cpp` state machine · `ui.cpp` rendering · `audio.cpp` speaker/voice queue ·
`stats.cpp` clock, slots, streaks (NVS) · `net.cpp` Wi-Fi/MQTT task · `proximity.cpp` LTR-553 wave ·
`config.cpp` JSON config + SD/LittleFS
