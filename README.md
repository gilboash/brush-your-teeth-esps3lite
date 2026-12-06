# Brush Your Teeth

**A small screen on the bathroom wall that gets kids to brush, and tells parents whether they did.**

Kids tap their own face, get ten seconds to grab the brush, then brush four zones of the mouth while
plaque monsters pop one by one. Finish and you get a star, a streak and some confetti. Parents get a
dashboard and a nudge on their phone when someone forgot, without ever asking "did you brush?"

Built for one family on an **M5Stack CoreS3 Lite** (a tiny ESP32-S3 touch screen with a camera), mounted
in the shower. The interface is in Hebrew.

<p align="center"><img src="docs/img/screens.png" alt="The four main screens: idle, pick your face, get ready, brush" width="760"></p>

## What the kids get

- **Their own face.** One big button per kid, each with their colour and an animal, or a photo taken
  with the timer's own camera.
- **A game, not a chore.** The mouth is split into four zones, and a zone lights up while you brush it.
  Every tooth hides a plaque monster that pops as time passes. A voice and a music loop guide each zone.
- **The right amount of time for each kid.** 1:20 by default, split into four equal zones, and
  you can give each kid their own time (one of ours brushes for two minutes).
- **A big red X.** If somebody just tapped it to play, one tap cancels the session, and it
  doesn't count as a brush.
- **Wakes up when someone walks in.** It notices movement or the light being switched on, and sleeps the
  rest of the time, so it can sit on the wall all day.

## Stars that can't be farmed

Every kid can earn up to **three stars a day**: one for the morning, one for the evening, and one bonus
for an extra brush. After that they can brush as often as they like, and they're still praised, but the
star turns grey and no more are added.

Stars are counted **per week** and start over every Sunday, so nobody carries an all-time lead
into a fight. Parents see last week's totals in a Sunday summary. The **streak** counts how many
brushing slots in a row were done on time.

<p align="center"><img src="docs/img/day-rules.svg" alt="Morning 04:00-11:00 and evening 17:00-23:30 each earn a star, plus one bonus star any time" width="760"></p>
<p align="center"><img src="docs/img/stars.png" alt="Done screens: morning or evening star, bonus star, and the daily cap reached" width="760"></p>

## What the parents get

Everything shows up in **Home Assistant** by itself, as one device with a handful of entities per kid:
who brushed this morning and evening, streaks, stars, a log of every session, and the battery. The
repo includes a ready dashboard and automations.

<p align="center"><img src="docs/img/wall-dashboard.jpg" alt="A tablet on the wall showing the Home Assistant dashboard" width="640"><br>
<sub>A spare tablet on the wall running the dashboard. Faces and names are blurred for this photo.</sub></p>

- **Notifications.** "Didn't brush this morning / this evening" at times you choose, to both parents,
  listing exactly who is missing. Alerts for a low battery or an unplugged device. A weekly star summary
  on Sunday.
- **A photo during brushing.** Partway through a session the camera takes one picture so a parent can see
  it was real. It goes only to your own Home Assistant, and you can turn it off.
- **Manage kids from the dashboard.** Add or remove a kid, rename them, pick their animal and colour, or take
  their profile photo with the timer's camera, all without touching any code.
- **Remind button.** Press it in Home Assistant and the timer says the kid's name and asks them to come
  and brush.

### A simple page, even without Home Assistant

The timer also serves its own page at **`http://brushtimer.local`** on your home network: today's
brushing, streaks, this week's and last week's stars, brush times, battery and connection. It only shows
what the timer knows and can't change anything. Home Assistant keeps the history, the photos and the
notifications.

<p align="center"><img src="docs/img/web-status.png" alt="The timer's own status page" width="760"></p>

## Built to live on a wall

- **Updates over Wi-Fi.** Once it's mounted you never take it down: new firmware goes over the air, and
  it refuses to update while someone is using it.
- **Runs on mains power, survives without.** The small battery is a backup that lasts about an hour and a
  half; on battery it dims and sleeps to stretch that, and Home Assistant warns you when it's unplugged.
- **Quiet when it should be.** A hard mute, and it never makes a sound on its own, only when a kid starts
  a session or when you press the remind button.
- **Private by design.** Stars, streaks and the kid list live on the device itself. The status page and the
  network console only answer devices on your home network.

<p align="center"><img src="docs/img/architecture.svg" alt="The timer talks to an MQTT broker, which feeds Home Assistant. The status page is served by the timer itself." width="760"></p>

## Make one

You need an M5Stack CoreS3 Lite, a USB-C cable, and (for the parent features) a Home Assistant with an MQTT
broker. A rough path:

1. Copy `data/config.example.json` to `data/config.json` and fill in your kids, Wi-Fi and broker.
2. Install [PlatformIO](https://platformio.org/) and flash over USB (the first time only).
3. Generate the Hebrew voice and sound assets, upload them, and mount it on the wall.
4. Paste `ha/dashboard.yaml` and `ha/automations.yaml` into Home Assistant.

Full steps are in **[docs/technical.md](docs/technical.md)** (build, config, assets, testing, code map) and
**[docs/home-assistant.md](docs/home-assistant.md)** (broker setup, every entity, dashboard, automations).

## Good to know

- It's a family project, tuned for one household: the interface and voice are Hebrew, and the
  voice lines are macOS text-to-speech (you can drop in your own recordings).
- On Home Assistant, a kid added from the dashboard is picked up by the notifications on its own, but you
  have to add that kid's column to the dashboard by hand.
- The Mosquitto setup described in the docs has no per-topic access rules, so anyone with a broker account
  can read the snapshots. The docs flag this and suggest adding an access-control file.
