# Home Assistant integration

The timer talks to Home Assistant only through **MQTT with discovery**. No custom
component and no YAML are needed for the entities: they appear by themselves under one device,
**טיימר צחצוח שיניים** (Toothbrush Timer). The dashboard and automations in [`../ha/`](../ha/)
are optional extras built on top of those entities.

```
 CoreS3 ──Wi-Fi──► Mosquitto (HA add-on) ──► HA MQTT integration ──► entities ──► dashboard / automations
        ◄── brushtimer/cmd/remind ◄────────── button.press / automations
```

## 1. Broker and account

Our setup (adapt as needed):

| | |
|---|---|
| Broker | Mosquitto add-on on the HA host, plain MQTT on port **1883** (no TLS on the LAN) |
| Authentication | the add-on authenticates MQTT clients **against HA user accounts** (`logins: []` in the add-on) |
| Device account | HA user **`brushtimer`**: group *system-users* (non-admin), **local-only** (LAN login only) |
| Discovery prefix | `homeassistant` (default) |
| HA version tested | 2026.9.1 (needs ≥ 2025.10 for `default_entity_id` in discovery) |

To create the account: *Settings → People → Users → Add user* (display name "Brush Timer",
username `brushtimer`, not admin, "Can only log in from the local network" on), then set its password.
Put host, user and password in `data/config.json` → `mqtt`.

> ⚠️ **No topic ACLs:** with this Mosquitto setup, every account that can connect can read and write
> *all* topics. That includes zigbee2mqtt command topics and this device's camera snapshots
> (`brushtimer/+/snapshot`, retained). The device itself only publishes under `brushtimer/#`
> (plus its discovery configs) and subscribes only to `brushtimer/cmd/#` and `brushtimer/status`.
> If that matters to you, add a Mosquitto ACL file that limits `brushtimer` to those topics and
> limits who can read the snapshots. You can also turn snapshots off with `"snapshot": {"enabled": false}`.

## 2. MQTT topics

`<base>` = `mqtt.base_topic` (default `brushtimer`), `<id>` = kid id from `config.json`.

| Topic | Dir | Retained | Payload |
|---|---|---|---|
| `<base>/status` | device → | yes | `online` / `offline` (LWT) |
| `<base>/<id>/state` | device → | yes | `{"morning":"ON","evening":"OFF","streak":3,"stars":5,"last_week":17}` |
| `<base>/<id>/event` | device → | no | `{"event_type":"completed"\|"aborted","kid":"<id>","duration":80,"credit":"star"\|"bonus"\|"none"}` (`credit` only on completed) |
| `<base>/<id>/snapshot` | device → | yes | raw JPEG, 320×240, taken `snapshot.at_seconds` into a session |
| `<base>/device` | device → | yes | `{"battery":87,"charging":true,"usb_power":true,"rssi":-64,"ip":"…","uptime_s":1234,"version":"2026.12.05"}` |
| `<base>/cmd/remind` | → device | no | kid id (e.g. `tom`), or `1`/`2`/`3` (position), or empty = everyone |

When they're sent:
- **state**: on change (after a session, at the morning/evening rollover), checked every 30 s, plus on every (re)connect.
- **event**: once per session. Aborted sessions are only reported if they lasted ≥ 10 s.
  Events are queued on the device while offline (up to 32).
- **device**: piggybacks on the same 30 s check. Sent only when the battery moved ≥ 2 %, charging
  toggled, or 10 min passed. There's no separate polling just for telemetry. A change in USB power is
  reported right away.
- **snapshot**: one per session. Only the newest unsent photo is kept if the broker is unreachable.

Morning/evening logic (on the device): the **morning window** is `times.morning_start`–`morning_end`
(04:00–11:00) and the **evening window** `times.evening_start`–`evening_end` (17:00–23:30). Brushing in
between (11:00–17:00, 23:30–04:00) doesn't count for a slot, only for the daily bonus star. A day runs
04:00 to 04:00, so 23:30–04:00 still belongs to the previous day. Once a window has closed unbrushed,
the streak drops to 0. The **streak** counts
consecutive brushing slots (morning, evening, morning, …) without missing one.
So after a missed morning the streak already reads 0 from 11:00. At the 20:30 didn't-brush alert, that
kid's 0 means the streak has already reset, not that it's about to. Brushing that evening starts a new
streak at 1.

**Stars are capped and weekly** (so the kids can't farm them, and nobody runs away with an all-time lead):
- per logical day at most **3 stars**: one for the morning slot, one for the evening slot, and one
  **bonus** for any extra session. A session past that still runs and still says "well done", but
  shows a grey star with "מספיק כוכבים להיום" (enough stars for today) and the event says `credit: none`.
- `stars` = **this week's** stars. The week starts **Sunday at `morning_start`** (04:00). The finished week
  is kept as `last_week` (max 21) for the weekly summary.

### Availability and the stale-LWT race
The device uses a **stable client id** (`brushtimer_<last 3 MAC bytes>`) and also subscribes to its
own `<base>/status`. After a reset or power cut, the broker may still publish the *previous*
connection's last-will `offline` up to 1.5 × keepalive (~45 s) later, after the new session
already said `online`. The device sees that and re-publishes `online` within ~0.1 s. So right
after a reboot you may see one same-second `offline → online` blip in history. That's expected.

## 3. Entities (created by discovery)

All under one device. Entity ids are fixed via `default_entity_id`, and every entity has a `unique_id`.

Per kid (`<id>` = kid id from `config.json`, e.g. `kid1`):

| Entity id | Name (he) | Notes |
|---|---|---|
| `binary_sensor.brushtimer_<id>_morning` | `<name> - בוקר` | brushed this morning |
| `binary_sensor.brushtimer_<id>_evening` | `<name> - ערב` | brushed this evening |
| `sensor.brushtimer_<id>_streak` | `<name> - רצף` | consecutive brushings without a miss |
| `sensor.brushtimer_<id>_stars` | `<name> - כוכבים השבוע` | stars this week (resets Sunday 04:00, max 3 a day) |
| `sensor.brushtimer_<id>_last_week` | `<name> - כוכבים בשבוע שעבר` | the previous week's stars (max 21) |
| `event.brushtimer_<id>_session` | `<name> - צחצוח` | `completed` / `aborted`, attrs `duration`, `kid`, `credit` (`star` / `bonus` / `none`) |
| `image.brushtimer_<id>_snapshot` | `<name> - תמונה` | last session photo (`unknown` until the first one) |
| `button.brushtimer_<id>_remind` | `<name> - תזכורת` | reminder screen + chime/voice on the device |

Device level:

| Entity id | Name (he) | Notes |
|---|---|---|
| `sensor.brushtimer_battery` | `סוללה` | %, device_class battery |
| `binary_sensor.brushtimer_power` | `חשמל` | external USB power present (from PMIC VBUS). Use this for "unplugged" alerts; `charging` turns off when the battery is full |
| `binary_sensor.brushtimer_charging` | `בטעינה` | diagnostic |
| `sensor.brushtimer_wifi_signal` | `עוצמת Wi-Fi` | dBm, diagnostic |

Device level, profile management (entity_category `config`):

| Entity id | Name (he) | Notes |
|---|---|---|
| `text.brushtimer_add_kid` | `הוספת ילד` | type a name and press Enter to add a kid (new id `kidN`) |

Per kid, profile management (entity_category `config`):

| Entity id | Name (he) | Notes |
|---|---|---|
| `text.brushtimer_<id>_name` | `<name> - שם` | rename (up to 16 characters, Hebrew is fine) |
| `select.brushtimer_<id>_avatar` | `<name> - דמות` | דוב / ארנב / חתול / צפרדע / ינשוף / תמונה (photo) |
| `select.brushtimer_<id>_color` | `<name> - צבע` | כחול / ירוק / כתום / ורוד / סגול / אדום / צהוב / טורקיז |
| `number.brushtimer_<id>_brush_time` | `<name> - זמן צחצוח` | total session length in seconds (40–300, step 20), split into 4 equal zones. Defaults to the global `brush_seconds` |
| `button.brushtimer_<id>_photo` | `<name> - צילום תמונת פרופיל` | device shows a live camera preview with a circle guide, counts down 4 s, takes the photo and uses it as the avatar |
| `button.brushtimer_<id>_remove` | `<name> - הסרה` | removes the kid **and their stats** (put a confirmation on it in the dashboard) |

HA shows friendly names with the device name in front ("טיימר צחצוח שיניים ילד א׳ - בוקר").
The dashboard overrides them with short labels.

### Power
The device is meant to be on USB all the time. The 200 mAh battery is a backup that lasts about
1.5 h (measured ≈ 40 %/h with Wi-Fi and the camera running). On battery the firmware switches to a
**saver mode**: Wi-Fi modem sleep on, backlight dims after 10 s and goes off after 30 s without
movement, and the camera motion check runs every 1.5 s instead of 0.4 s. Everything reverts when
USB power returns.

### Managing kids from Home Assistant
- **Where it's stored:** the first time a kid is changed from HA, the whole kid list moves to the
  device's NVS, which survives OTA and `uploadfs`. After that, `kids` in `data/config.json` is only
  the initial seed. The console command `kidsreset` goes back to it.
- **Names** are drawn on the device with a built-in Hebrew + Latin font (generated from SF Hebrew
  Rounded by `tools/gen_assets.py`), so any name typed in HA works right away. A spoken name
  (`kidname_<id>.wav`) only exists for kids you generated voice lines for; others just skip it.
- **Profile photos** are 128×128 JPEGs, saved on the device (`/avatars/<id>.jpg`) **and** retained on the
  broker at `<base>/<id>/avatar`. After a reflash/`uploadfs` wipes the file, the device restores it from
  the broker on the next connect.
- **Timing:** add, remove, photo and brush-time changes wait until nobody is mid-session (they run when
  the device is next idle). Rename, avatar and colour apply immediately.
- **Brush time per kid:** set it from HA or in `config.json` as `"brush_seconds"` on a kid. Kids without
  their own value use the top-level `brush_seconds` (default 80 s = 4 × 20 s).
- **Removing** a kid deletes its HA entities (empty retained discovery), its retained topics and its stats.
- Up to **6 kids**. The pick-kid screen switches to a 2×2 / 2×3 grid when there are more than 3.
- ⚠ **Adding a kid: notifications follow automatically, the dashboard doesn't.** The didn't-brush
  automation finds kids at run time. The per-kid dashboard **columns** (and the management card's
  per-kid section) are fixed, because core Lovelace can't generate cards from a template. Copy a column
  for the new `kidN` by hand, or use auto-entities (HACS).

## 4. Dashboard — `ha/dashboard.yaml`

Dashboard **צחצוח שיניים**, url path `/brush-teeth`, icon `mdi:toothbrush-paste`:
- header card: summary table (בוקר / ערב / רצף / כוכבים השבוע / שבוע שעבר for every kid) and a connected/disconnected line
- a "ניהול ילדים" (manage kids) card: add a kid, and per kid name / avatar / colour / take photo /
  remove (with confirmation)
- one column per kid: sun (morning) and moon (evening) tiles, streak and stars, a remind button, the
  last photo (hidden by a conditional card until one exists, with an "updated … ago" caption), and a
  7-day logbook of `event.brushtimer_<id>_session`

To install: *Settings → Dashboards → Add dashboard*, open it, *⋮ → Edit → Raw configuration editor*,
paste `ha/dashboard.yaml`, and replace the kid ids if yours differ. RTL follows each HA user's
profile language (Hebrew → RTL); a dashboard can't force it.

## 5. Automations — `ha/automations.yaml`

- **Device alerts** (one parent):
  - **unplugged**: `binary_sensor.brushtimer_power` off for 2 min, with the battery %
  - **low battery**: below 30 % for 1 min, only while unplugged (at ≈ 30–40 %/h on battery, 20 % was too late)
  - **offline**: unavailable for 30 min (a dead battery can't report anything else)
  - **power restored**: power goes off → on, held 30 s (a reboot doesn't trigger it)
  - The offline branch watches one kid's streak sensor only as an *availability canary*: all
    brushtimer entities go unavailable together with the LWT.
  - Note: a `for:` state trigger only fires on a fresh state change, so an outage that started
    before the automation existed won't alert retroactively.
- **Didn't brush**: at a morning and an evening check time (`input_datetime` helpers, editable on
  the dashboard; defaults 08:00 / 20:30) → notify both parents with the list of kids who haven't
  brushed yet, in alphabetical order. Nothing is sent if everyone brushed. Kids are discovered
  dynamically from `binary_sensor.brushtimer_*_morning|evening` (names from `text.brushtimer_<id>_name`).
- **Weekly summary**: Sunday 09:00 → both parents get each kid's `last_week` stars and current streak
  (alphabetical, kids discovered at run time like the didn't-brush alert).
- *(optional, not enabled)* press `button.brushtimer_<id>_remind` at a set time for kids who
  haven't brushed, so the device itself plays the reminder.

Notify targets are placeholders (`notify.mobile_app_PARENT1`, `notify.mobile_app_PARENT2`):
replace them with your phones' services (*Developer tools → Actions → search "notify.mobile_app"*).

## 6. Local status page (no HA needed)

`http://<hostname>.local/` (default `http://brushtimer.local/`) is served by the device itself: one card per
kid (morning/evening, streak, this week's stars, last week, brush time) plus battery, Wi-Fi and HA
connection, refreshing every 15 s. JSON at `/api/state`. It's read-only. The stars, streaks and kid list live on the device (NVS); HA keeps its history and
the broker keeps the snapshots and photos. Nothing moved. Only home-network
clients are answered (private IPv4, IPv6 link-local/ULA, or the device's own IPv6 /64).

## 7. Testing without the kids

- From any MQTT client: `mosquitto_sub -h <broker> -u brushtimer -P … -t 'brushtimer/#' -v`
- Reminder: press the button in HA, or publish the kid id to `brushtimer/cmd/remind`
  (this makes sound on the device).
- Device side: `tools/netctl.py` (network console, see [technical.md](technical.md#testing-without-touching-the-kids)). `snappub <n>` publishes a test
  snapshot for kid n, and `state` shows connection and presence info. It refuses to run while
  someone is using the device.
