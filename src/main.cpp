// Kids Toothbrush Timer — M5Stack CoreS3 Lite
// State machine: IDLE -> SELECT -> BRUSHING -> DONE -> IDLE  (+ SETTINGS via long-press on idle)
//
// Timing rule: brushing time is derived only from millis() deltas, never from
// frame counts, so a slow frame can't stretch or shrink the 2 minutes.

#include <M5Unified.h>
#include <WiFi.h>
#include <LittleFS.h>
#include "audio.h"
#include "camera.h"
#include "kids.h"
#include "config.h"
#include "net.h"
#include "proximity.h"
#include "stats.h"
#include "ui.h"

enum class State { IDLE, SELECT, PREPARE, BRUSHING, DONE, SETTINGS, PHOTO };

static State g_state = State::IDLE;
static uint32_t g_stateSince = 0;
static uint32_t g_lastInteraction = 0;  // touch / explicit actions (state timeouts)
static uint32_t g_lastPresence = 0;     // any sign of someone: touch, wave, motion, lights on
static uint32_t g_lastFrame = 0;

// brightness
static uint8_t g_bright = 0;

// brushing session
static int g_kid = 0;
static uint32_t g_accMs = 0;       // elapsed time banked before the current run
static uint32_t g_runStart = 0;    // millis() when the current run started
static bool g_paused = false;
static uint32_t g_pausedAt = 0;
static int g_zone = 0;
static int g_popped = 0;
static uint32_t g_popAt[16];
static bool g_snapTaken = false;

// Demo mode (console only, for README screenshots): sample kids and numbers, RAM only. Nothing is
// saved, nothing goes to Home Assistant (state sync, session events and snapshots are off), and any
// HA command or a 3 min timeout restores the real kids and stats.
static bool g_demo = false;
static uint32_t g_demoEnd = 0;
static KidConfig g_demoBackup[MAX_KIDS];
static int g_prepTick = -1;  // last countdown second that ticked

// done screen
static uint16_t g_doneStreak = 0;
static uint32_t g_doneStars = 0;
static bool g_doneGrew = false;
static uint8_t g_doneCredit = CREDIT_SLOT;

// HA reminder
static int g_remindKid = -1;
static uint32_t g_remindUntil = 0;

// HA state sync
static net::KidState g_sentState[MAX_KIDS];
static bool g_sentValid[MAX_KIDS] = {};
static uint32_t g_lastStateCheck = 0;

// Serial test interface (USB CDC, 115200). One command per line:
//   tap X Y | hold | wave | skip SECONDS | time EPOCH_UTC | vol N | remind K | shot | state
//   stats | resetstats
// Used to drive and screenshot the UI from a computer without touching the device.
static bool g_injTap = false, g_injHold = false, g_injWave = false;
static int g_injX = 0, g_injY = 0;
static bool g_wantShot = false;
static Print* g_shotOut = &Serial;
static String g_cmd;
static Print* g_out = &Serial;  // where command replies go (USB serial or network console)

// Network console: same commands over TCP port 2323 once the device is mounted
// away from USB. First line must be the OTA password.
static WiFiServer g_console(2323);
static WiFiClient g_conn;
static bool g_connAuthed = false;
static bool g_consoleStarted = false;
static String g_netCmd;

static constexpr uint32_t kSelectTimeoutMs = 20000;
static constexpr uint32_t kPauseTimeoutMs = 3 * 60 * 1000;
static constexpr uint32_t kSettingsTimeoutMs = 60000;
static constexpr uint32_t kRemindMs = 2 * 60 * 1000;
static constexpr uint32_t kMinReportMs = 10000;  // shorter aborted sessions aren't reported

static uint32_t totalMs() { return (uint32_t)kidBrushSeconds(g_kid) * 1000; }
static uint32_t elapsedMs() { return g_accMs + (g_paused ? 0 : millis() - g_runStart); }

static void enter(State s) {
  g_state = s;
  g_stateSince = millis();
  g_lastInteraction = millis();
}

static void syncHaState(bool force) {
  if (g_demo) return;
  for (int i = 0; i < cfg.kidCount; i++) {
    net::KidState st{stats::brushedMorning(i), stats::brushedEvening(i), stats::liveStreak(i),
                     stats::weekStars(i), stats::lastWeekStars(i)};
    if (force || !g_sentValid[i] || st != g_sentState[i]) {
      net::publishState(cfg.kids[i].id, st);
      g_sentState[i] = st;
      g_sentValid[i] = true;
    }
  }
}

static void startBrushing(int kid) {
  g_kid = kid;
  g_accMs = 0;
  g_runStart = millis();
  g_paused = false;
  g_zone = 0;
  g_popped = 0;
  g_snapTaken = false;
  g_remindKid = -1;
  audio::clearVoice();
  audio::sfx(audio::SFX_CHIME);
  if (!cfg.prepareSeconds)  // otherwise the name was already said on the prepare screen
    audio::voice((String("kidname_") + cfg.kids[kid].id).c_str());
  if (!audio::voice("start")) audio::voice("zone_1");
  audio::startMusic(kid);
  enter(State::BRUSHING);
}

// "Get ready" countdown: grab the brush and toothpaste before the timer starts.
static void startPrepare(int kid) {
  if (!cfg.prepareSeconds) {
    startBrushing(kid);
    return;
  }
  g_kid = kid;
  g_prepTick = -1;
  g_remindKid = -1;
  audio::clearVoice();
  audio::voice((String("kidname_") + cfg.kids[kid].id).c_str());
  audio::voice("prepare");
  enter(State::PREPARE);
}

static void abortBrushing() {
  uint32_t e = elapsedMs();
  audio::stopMusic();
  audio::clearVoice();
  if (e >= kMinReportMs && !g_demo) net::publishSession(cfg.kids[g_kid].id, e / 1000, false);
  enter(State::IDLE);
}

static void finishBrushing() {
  audio::stopMusic();
  audio::clearVoice();
  if (g_demo) {
    enter(State::IDLE);
    return;
  }
  g_doneCredit = stats::recordCompleted(g_kid, &g_doneGrew);
  g_doneStreak = stats::liveStreak(g_kid);
  g_doneStars = stats::weekStars(g_kid);
  // Over the daily cap: still praise the brushing, but no fanfare/confetti for a star they didn't get.
  audio::sfx(g_doneCredit == CREDIT_NONE ? audio::SFX_CHIME : audio::SFX_FANFARE);
  audio::voice("done");
  net::publishSession(cfg.kids[g_kid].id, kidBrushSeconds(g_kid), true, g_doneCredit);
  syncHaState(false);
  if (g_doneCredit != CREDIT_NONE) ui::startConfetti();
  enter(State::DONE);
}

static void setPaused(bool p) {
  if (p == g_paused) return;
  if (p) {
    g_accMs += millis() - g_runStart;
    g_pausedAt = millis();
  } else {
    g_runStart = millis();
  }
  g_paused = p;
  audio::pauseMusic(p);
  audio::sfx(audio::SFX_TAP);
}

static void updateBrushing() {
  uint32_t e = elapsedMs();
  if (e >= totalMs()) {
    finishBrushing();
    return;
  }
  uint32_t zoneMs = totalMs() / 4;
  int zone = min(3, (int)(e / zoneMs));
  int popped = min(16, (int)(e / (zoneMs / 4)));
  if (cfg.snapshotEnabled && !g_demo && !g_snapTaken && !g_paused && e >= cfg.snapshotAtSec * 1000UL) {
    g_snapTaken = true;
    net::requestSnapshot(cfg.kids[g_kid].id);
  }
  bool zoneChanged = zone != g_zone;
  bool newPop = popped > g_popped;
  while (g_popped < popped) g_popAt[g_popped++] = millis();
  if (zoneChanged) {
    g_zone = zone;
    audio::sfx(audio::SFX_CHIME);
    audio::voice((String("zone_") + (zone + 1)).c_str());
  } else if (newPop) {
    audio::sfx(audio::SFX_POP);
  }
  if (g_paused && millis() - g_pausedAt > kPauseTimeoutMs) abortBrushing();
}

// Profile photo state
static int g_photoKid = -1;
static bool g_photoTaken = false;
static constexpr uint32_t kPhotoCountdownMs = 4000;

static void endDemo() {
  if (!g_demo) return;
  g_demo = false;
  for (int i = 0; i < cfg.kidCount; i++) cfg.kids[i] = g_demoBackup[i];
  stats::begin();  // real numbers back from NVS
  ui::reloadKids();
  audio::clearVoice();
  audio::stopMusic();
  enter(State::IDLE);
  Serial.println("[demo] off");
}

static void beginDemo() {
  g_demoEnd = millis() + 180000;
  if (g_demo) return;
  for (int i = 0; i < cfg.kidCount; i++) g_demoBackup[i] = cfg.kids[i];
  struct D { const char* name; const char* avatar; uint32_t color; uint16_t streak, week, last; bool morning; };
  static const D demo[] = {{"נועה", "cat", 0xFF4FA3, 5, 9, 17, true},
                           {"יובל", "bear", 0x2FA8FF, 12, 14, 21, true},
                           {"אורי", "frog", 0x44D16A, 2, 4, 11, false}};
  SlotInfo cur = currentSlot();
  for (int i = 0; i < cfg.kidCount && i < 3; i++) {
    cfg.kids[i].name = demo[i].name;
    cfg.kids[i].avatar = demo[i].avatar;
    cfg.kids[i].color = demo[i].color;
    KidStats& s = stats::get(i);
    s.streak = demo[i].streak;
    s.lastSlot = cur.slot();
    s.weekStars = demo[i].week;
    s.lastWeekStars = demo[i].last;
    s.week = (cur.day + 4) / 7;  // current week, so stats::roll() leaves it (and NVS) alone
    s.morningDay = demo[i].morning ? cur.day : -1;
    s.eveningDay = -1;
  }
  g_demo = true;
  ui::reloadKids();
  Serial.println("[demo] on");
}

// The kid list changed (HA add/remove, or console kidsreset): reload everything indexed by kid.
static void kidsChanged() {
  stats::begin();
  ui::reloadKids();
  net::syncKids();
  for (int i = 0; i < MAX_KIDS; i++) g_sentValid[i] = false;
  g_kid = 0;
  syncHaState(true);
}

static const char* stateName() {
  switch (g_state) {
    case State::IDLE: return "IDLE";
    case State::SELECT: return "SELECT";
    case State::PREPARE: return "PREPARE";
    case State::BRUSHING: return "BRUSHING";
    case State::DONE: return "DONE";
    case State::SETTINGS: return "SETTINGS";
    case State::PHOTO: return "PHOTO";
  }
  return "?";
}

static void handleCommand(String c) {
  c.trim();
  if (!c.length()) return;
  int a = 0, b = 0;
  long l = 0;
  if (sscanf(c.c_str(), "tap %d %d", &a, &b) == 2) {
    g_injTap = true; g_injX = a; g_injY = b;
  } else if (c == "hold") {
    g_injHold = true;
  } else if (c == "wave") {
    g_injWave = true;
  } else if (sscanf(c.c_str(), "skip %d", &a) == 1) {
    if (g_state == State::BRUSHING) g_accMs += a * 1000;
  } else if (sscanf(c.c_str(), "time %ld", &l) == 1) {
    clock_::setEpoch((time_t)l);
  } else if (sscanf(c.c_str(), "vol %d", &a) == 1) {
    audio::setVolume(constrain(a, 0, 255));
  } else if (sscanf(c.c_str(), "remind %d", &a) == 1) {
    net::Command rc{};
    rc.type = net::CMD_REMIND;
    if (a >= 0 && a < cfg.kidCount) strlcpy(rc.id, cfg.kids[a].id.c_str(), sizeof rc.id);
    net::injectCommand(rc);
  } else if (c == "resetstats") {
    stats::resetAll();
    syncHaState(true);
  } else if (c == "stats") {
    for (int i = 0; i < cfg.kidCount; i++) {
      KidStats& k = stats::get(i);
      g_out->printf("STATS %s week=%u last_week=%u total=%u streak=%u live=%u best=%u morning=%d evening=%d "
                    "bonus_day=%ld slot=%ld\n",
                    cfg.kids[i].id.c_str(), stats::weekStars(i), stats::lastWeekStars(i), k.total, k.streak,
                    stats::liveStreak(i), k.bestStreak, stats::brushedMorning(i), stats::brushedEvening(i),
                    (long)k.bonusDay, (long)k.lastSlot);
    }
  } else if (sscanf(c.c_str(), "snappub %d", &a) == 1) {  // test: snapshot -> MQTT for kid a
    if (a >= 0 && a < cfg.kidCount) net::requestSnapshot(cfg.kids[a].id);
  } else if (sscanf(c.c_str(), "photo %d", &a) == 1) {  // test: take a profile photo for kid a
    net::Command pc{};
    pc.type = net::CMD_PHOTO;
    if (a >= 0 && a < cfg.kidCount) strlcpy(pc.id, cfg.kids[a].id.c_str(), sizeof pc.id);
    net::injectCommand(pc);
  } else if (c.startsWith("addkid ")) {  // test: same as HA "add kid"
    net::Command ac{};
    ac.type = net::CMD_ADD;
    strlcpy(ac.arg, c.substring(7).c_str(), sizeof ac.arg);
    net::injectCommand(ac);
  } else if (sscanf(c.c_str(), "rmkid %d", &a) == 1) {
    net::Command xc{};
    xc.type = net::CMD_REMOVE;
    if (a >= 0 && a < cfg.kidCount) strlcpy(xc.id, cfg.kids[a].id.c_str(), sizeof xc.id);
    net::injectCommand(xc);
  } else if (sscanf(c.c_str(), "brushtime %d %ld", &a, &l) == 2) {  // test: same as the HA number
    net::Command bc{};
    bc.type = net::CMD_BRUSH_TIME;
    if (a >= 0 && a < cfg.kidCount) strlcpy(bc.id, cfg.kids[a].id.c_str(), sizeof bc.id);
    snprintf(bc.arg, sizeof bc.arg, "%ld", l);
    net::injectCommand(bc);
  } else if (c == "demo on") {
    if (g_state == State::IDLE) beginDemo();
  } else if (c == "demo off") {
    endDemo();
  } else if (g_demo && sscanf(c.c_str(), "demo done %d %d", &a, &b) == 2) {  // kid, credit 0/1/2
    g_demoEnd = millis() + 180000;
    g_kid = constrain(a, 0, cfg.kidCount - 1);
    g_doneStreak = stats::get(g_kid).streak;
    g_doneStars = stats::get(g_kid).weekStars;
    g_doneGrew = true;
    g_doneCredit = constrain(b, 0, 2);
    if (g_doneCredit != CREDIT_NONE) ui::startConfetti();
    enter(State::DONE);
  } else if (c == "kids") {
    for (int i = 0; i < cfg.kidCount; i++)
      g_out->printf("KID %d id=%s name=%s avatar=%s color=%06lX brush=%us\n", i, cfg.kids[i].id.c_str(),
                    cfg.kids[i].name.c_str(), cfg.kids[i].avatar.c_str(), (unsigned long)cfg.kids[i].color,
                    kidBrushSeconds(i));
  } else if (c == "kidsreset") {  // back to the kids in data/config.json
    kids::resetToConfig();
    kidsChanged();
  } else if (c == "snap") {  // test: capture a JPEG and dump it over serial
    uint8_t* jpg = nullptr;
    size_t len = 0;
    if (cam::captureJpeg(&jpg, &len)) {
      g_out->printf("JPEG %u\n", (unsigned)len);
      g_out->write(jpg, len);
      
      free(jpg);
    } else {
      g_out->println("ERR no camera");
    }
    return;
  } else if (c == "shot") {
    g_wantShot = true;
    g_shotOut = g_out;
    g_lastFrame = 0;  // render now
    return;
  } else if (c != "state") {
    g_out->printf("ERR unknown: %s\n", c.c_str());
    return;
  }
  g_out->printf("OK quiet=%lus bright=%u motion=%u als=%u prox=%u/%u ", (unsigned long)((millis() - g_lastPresence) / 1000),
                g_bright, cam::motionScore(), proximity::ambient(), proximity::raw(), proximity::baseline());
  g_out->printf("state=%s kid=%d elapsed=%lu zone=%d popped=%d paused=%d vol=%u heap=%u psram=%u\n",
                stateName(), g_kid, (unsigned long)(g_state == State::BRUSHING ? elapsedMs() : 0), g_zone,
                g_popped, g_paused, audio::volume(), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
}

static void pollSerial() {
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') {
      g_out = &Serial;
      handleCommand(g_cmd);
      g_cmd = "";
    } else if (g_cmd.length() < 64) {
      g_cmd += ch;
    }
  }
}

static void pollConsole() {
  if (!cfg.otaPassword.length() || !net::wifiUp()) return;
  if (!g_consoleStarted) {
    g_console.begin();
    g_consoleStarted = true;
  }
  if (!g_conn || !g_conn.connected()) {
    WiFiClient c = g_console.accept();
    if (c && !net::isLocalClient(c.remoteIP())) {
      c.stop();  // home network only
    } else if (c) {
      g_conn = c;
      g_conn.setNoDelay(true);
      g_connAuthed = false;
      g_netCmd = "";
    }
    return;
  }
  while (g_conn.available()) {
    char ch = g_conn.read();
    if (ch == '\n' || ch == '\r') {
      if (!g_netCmd.length()) continue;
      if (!g_connAuthed) {
        g_connAuthed = g_netCmd == cfg.otaPassword;
        g_conn.println(g_connAuthed ? "OK auth" : "ERR auth");
        if (!g_connAuthed) g_conn.stop();
      } else {
        g_out = &g_conn;
        handleCommand(g_netCmd);
        g_out = &Serial;
      }
      g_netCmd = "";
    } else if (g_netCmd.length() < 64) {
      g_netCmd += ch;
    }
  }
}

// External 5 V present? (The battery is only a short backup: ~200 mAh lasts about 1.5 h.)
static bool onUsbPower() {
  int mv = M5.Power.getVBUSVoltage();
  return mv < 0 || mv > 4000;  // unknown -> assume USB
}
static bool g_lowPower = false;

static void updatePowerMode(uint32_t now) {
  static uint32_t last = 0;
  if (now - last < 2000) return;
  last = now;
  bool low = !onUsbPower();
  if (low == g_lowPower) return;
  g_lowPower = low;
  Serial.printf("[power] %s\n", low ? "on battery -> saver mode" : "USB power -> normal mode");
  net::setLowPower(low);
  cam::setMotionInterval(low ? 1500 : 400);
  g_lastStateCheck = 0;  // report the power change to HA right away
}

static void setBrightness(uint8_t target) {
  if (g_bright == target) return;
  // fade: fast up, slow down
  int step = target > g_bright ? 40 : 4;
  int b = g_bright + constrain((int)target - (int)g_bright, -step, step);
  g_bright = b;
  M5.Display.setBrightness(g_bright);
}

void setup() {
  auto mcfg = M5.config();
  mcfg.serial_baudrate = 115200;
  mcfg.internal_mic = false;  // keep I2S for the speaker only
  M5.begin(mcfg);
  M5.Display.setRotation(1);
  M5.Display.setBrightness(cfg.brightActive);
  M5.Display.fillScreen(TFT_BLACK);
  M5.Touch.setHoldThresh(1500);
  Serial.println("\n[boot] toothbrush timer");

  if (!storage::begin()) Serial.println("[boot] no filesystem!");
  loadConfig();
  clock_::begin();
  kids::begin();  // HA-edited kid list (NVS) overrides config.json
  stats::begin();
  ui::begin();
  audio::begin();
  proximity::begin();
  cam::begin();
  net::begin();

  g_bright = cfg.brightActive;
  M5.Display.setBrightness(g_bright);
  syncHaState(true);
  enter(State::IDLE);
}

void loop() {
  M5.update();
  audio::update();
  uint32_t now = millis();

  // ---- inputs ----
  pollSerial();
  pollConsole();
  auto td = M5.Touch.getDetail();
  bool tap = td.wasClicked() || g_injTap;
  bool hold = td.wasHold() || g_injHold;
  bool touched = td.isPressed() || g_injTap || g_injHold;
  bool wave = proximity::update() || g_injWave;
  if (g_injTap) {
    td.x = g_injX;
    td.y = g_injY;
  }
  g_injTap = g_injHold = g_injWave = false;
  if (touched) g_lastInteraction = now;
  // Presence only wakes the screen; starting a session always takes a tap.
  bool motion = cam::takeMotion();
  bool lightsOn = proximity::takeLightsOn();
  if (touched || wave || motion || lightsOn) {
    if (now - g_lastPresence > 2000 && (wave || motion || lightsOn))
      Serial.printf("[wake] %s%s%s\n", wave ? "proximity " : "", motion ? "motion " : "", lightsOn ? "lights " : "");
    g_lastPresence = now;
  }
  if (g_lastInteraction > g_lastPresence) g_lastPresence = g_lastInteraction;

  if (net::takeNtpSynced()) clock_::onNtpSynced();
  if (g_demo && now > g_demoEnd) endDemo();

  // Commands from HA. Changes that reshuffle the kid list (add/remove) or need the
  // screen (photo) wait until nobody is mid-session.
  static net::Command deferred[6];
  static int deferredN = 0;
  net::Command cmd;
  auto handle = [&](const net::Command& c) -> bool {  // false = try again later
    if (g_demo) endDemo();  // never let sample data reach HA / NVS
    int k = kids::indexOf(c.id);
    bool busy = g_state != State::IDLE && g_state != State::SETTINGS;
    switch (c.type) {
      case net::CMD_REMIND:
        if (g_state != State::IDLE) return true;  // already at the device: drop
        g_remindKid = k >= 0 ? k : -2;
        g_remindUntil = now + kRemindMs;
        g_lastInteraction = now;
        audio::sfx(audio::SFX_CHIME);
        if (k >= 0) audio::voice((String("kidname_") + c.id).c_str());
        audio::voice("remind");
        return true;
      case net::CMD_ADD:
        if (busy) return false;
        if (kids::add(c.arg) >= 0) kidsChanged();
        return true;
      case net::CMD_REMOVE:
        if (busy) return false;
        if (k >= 0) {
          stats::forget(c.id);
          LittleFS.remove(String("/avatars/") + c.id + ".jpg");
          kids::remove(k);
          kidsChanged();
        }
        return true;
      case net::CMD_RENAME:
        if (k >= 0 && kids::rename(k, c.arg)) net::syncKids();
        return true;
      case net::CMD_AVATAR:
        if (k < 0) return true;
        if ((!strcmp(c.arg, "תמונה") || !strcmp(c.arg, "photo")) &&
            !LittleFS.exists(String("/avatars/") + c.id + ".jpg")) {
          net::syncKids();  // no photo yet: keep the old choice (HA select snaps back)
          return true;
        }
        if (kids::setAvatarHe(k, c.arg)) {
          ui::reloadAvatar(k);
          net::syncKids();
        }
        return true;
      case net::CMD_COLOR:
        if (k >= 0 && kids::setColorHe(k, c.arg)) net::syncKids();
        return true;
      case net::CMD_BRUSH_TIME:
        if (busy) return false;  // never change the length of a running session
        if (k >= 0) {
          kids::setBrushSeconds(k, (int)lroundf(atof(c.arg)));
          net::syncKids();  // also snaps HA back if the value was rejected
        }
        return true;
      case net::CMD_PHOTO:
        if (busy) return false;
        if (k >= 0 && cam::present()) {
          g_photoKid = k;
          g_photoTaken = false;
          enter(State::PHOTO);
        }
        return true;
      case net::CMD_AVATAR_FILE:
        if (k >= 0) {
          if (LittleFS.exists(String("/avatars/") + c.id + ".jpg") && cfg.kids[k].avatar != "photo")
            kids::setPhoto(k, true), net::syncKids();
          ui::reloadAvatar(k);
        }
        return true;
      default:
        return true;
    }
  };
  for (int i = 0; i < deferredN;) {  // retry deferred ones first, in order
    if (handle(deferred[i])) {
      memmove(&deferred[i], &deferred[i + 1], (deferredN - i - 1) * sizeof(net::Command));
      deferredN--;
    } else {
      i++;
    }
  }
  while (net::pollCommand(cmd))
    if (!handle(cmd) && deferredN < 6) deferred[deferredN++] = cmd;
  if (g_remindKid != -1 && (int32_t)(now - g_remindUntil) > 0) g_remindKid = -1;

  // ---- state machine ----
  switch (g_state) {
    case State::IDLE:
      if (hold) {
        g_remindKid = -1;
        enter(State::SETTINGS);
      } else if (tap) {
        audio::sfx(audio::SFX_TAP);
        if (cfg.kidCount == 1)
          startPrepare(0);
        else
          enter(State::SELECT);
      }
      break;

    case State::SELECT:
      if (tap) {
        int k = ui::selectHit(td.x, td.y);
        if (k >= 0) startPrepare(k);
      } else if (now - g_lastInteraction > kSelectTimeoutMs) {
        enter(State::IDLE);
      }
      break;

    case State::PREPARE: {
      uint32_t prepMs = cfg.prepareSeconds * 1000UL, el = now - g_stateSince;
      if (hold || (tap && ui::cancelHit(td.x, td.y))) {  // X (or long press) = cancel
        audio::clearVoice();
        enter(State::IDLE);
      } else if ((tap && el > 600) || el >= prepMs) {  // tap = ready early
        startBrushing(g_kid);
      } else {
        int secLeft = (prepMs - el + 999) / 1000;
        if (secLeft <= 3 && secLeft != g_prepTick) {  // tick on 3, 2, 1
          g_prepTick = secLeft;
          audio::sfx(audio::SFX_TAP);
        }
      }
      break;
    }

    case State::BRUSHING:
      if (hold || (tap && ui::cancelHit(td.x, td.y))) {  // X (or long press) = cancel
        abortBrushing();
        break;
      }
      if (tap) setPaused(!g_paused);
      updateBrushing();
      break;

    case State::DONE:
      {
        // enter() may have run later in this same pass than `now` was read: never underflow.
        uint32_t el = now > g_stateSince ? now - g_stateSince : 0;
        if ((tap && el > 1500) || el > cfg.doneReturnSeconds * 1000UL) enter(State::IDLE);
      }
      break;

    case State::PHOTO: {
      uint32_t el = now - g_stateSince;
      if (hold || (tap && el > 600)) {  // cancel
        enter(State::IDLE);
      } else if (!g_photoTaken && el >= kPhotoCountdownMs) {
        g_photoTaken = true;
        uint8_t* jpg = nullptr;
        size_t len = 0;
        const KidConfig& kc = cfg.kids[g_photoKid];
        if (cam::avatarJpeg(&jpg, &len, 128)) {
          LittleFS.mkdir("/avatars");
          File f = LittleFS.open("/avatars/" + kc.id + ".jpg", "w");
          if (f) {
            f.write(jpg, len);
            f.close();
          }
          Serial.printf("[photo] %s: %u bytes\n", kc.id.c_str(), (unsigned)len);
          net::publishAvatar(kc.id, jpg, len);  // broker keeps a copy (survives reflashing)
          kids::setPhoto(g_photoKid, true);
          ui::reloadAvatar(g_photoKid);
          net::syncKids();
          audio::sfx(audio::SFX_CHIME);
        }
      } else if (g_photoTaken && el >= kPhotoCountdownMs + 2500) {
        enter(State::IDLE);
      }
      break;
    }

    case State::SETTINGS:
      if (tap) {
        switch (ui::settingsHit(td.x, td.y)) {
          case ui::BTN_VOL_DOWN: audio::setVolume(max(0, audio::volume() - 20)); audio::sfx(audio::SFX_CHIME); break;
          case ui::BTN_VOL_UP:   audio::setVolume(min(255, audio::volume() + 20)); audio::sfx(audio::SFX_CHIME); break;
          case ui::BTN_TEST:     audio::sfx(audio::SFX_FANFARE); break;
          case ui::BTN_EXIT:     enter(State::IDLE); break;
          default: break;
        }
      } else if (now - g_lastInteraction > kSettingsTimeoutMs) {
        enter(State::IDLE);
      }
      break;
  }

  // HA state: publish changes (incl. morning/evening rollover) every 30 s.
  // Battery rides along on the same check and is only sent when it moved by >= 2 %,
  // charging toggled, or 10 min passed: no extra traffic just for telemetry.
  if (now - g_lastStateCheck > 30000) {
    g_lastStateCheck = now;
    stats::tick();  // Sunday rollover of the weekly stars
    syncHaState(false);
    static net::DeviceState lastDev{-2, false, true};
    static uint32_t lastDevSent = 0;
    int lvl = M5.Power.getBatteryLevel();
    net::DeviceState d{(int8_t)(lvl >= 0 && lvl <= 100 ? lvl : -1),
                       M5.Power.isCharging() == m5::Power_Class::is_charging, onUsbPower()};
    if (lastDev.battery == -2 || abs(d.battery - lastDev.battery) >= 2 || d.charging != lastDev.charging ||
        d.usbPower != lastDev.usbPower || now - lastDevSent > 600000) {
      net::publishDevice(d);
      lastDev = d;
      lastDevSent = now;
    }
  }

  // ---- brightness ----
  // Idle: full -> dim after idle_dim_seconds -> backlight off after idle_off_seconds,
  // counted from the last presence (touch, proximity, camera motion, lights on).
  updatePowerMode(now);
  uint32_t quiet = now - g_lastPresence;
  bool idleish = g_state == State::IDLE && g_remindKid == -1;
  // On battery: dim after 10 s and switch off after 30 s to stretch the small backup battery.
  uint32_t offMs = g_lowPower ? 30000UL : cfg.idleOffSeconds * 1000UL;
  uint32_t dimMs = g_lowPower ? 10000UL : cfg.idleDimSeconds * 1000UL;
  bool off = idleish && quiet > offMs;
  bool dim = idleish && !off && quiet > dimMs;
  uint8_t target = off ? 0 : dim ? cfg.brightDim : cfg.brightActive;
  static uint8_t lastTarget = 255;
  if (target != lastTarget) {
    cam::suppressMotion(2000);  // the screen's own light change must not count as movement
    if (lastTarget == 0) g_lastFrame = 0;  // waking: draw a fresh frame right away
    lastTarget = target;
  }
  setBrightness(target);

  // Battery + screen off: deepest idle that still reacts instantly to touch, a hand near
  // the screen or the light switching on. Camera motion stops, CPU drops to 80 MHz,
  // Wi-Fi stays connected (modem sleep) so HA stays online and reminders still arrive.
  bool deepIdle = g_lowPower && off && g_bright == 0;
  static bool wasDeep = false;
  if (deepIdle != wasDeep) {
    wasDeep = deepIdle;
    cam::pauseMotion(deepIdle);
    setCpuFrequencyMhz(deepIdle ? 80 : 240);
    Serial.printf("[power] deep idle %s\n", deepIdle ? "on (80 MHz, camera paused)" : "off (240 MHz)");
  }
  if (off && g_bright == 0) {  // nothing to show: skip rendering entirely
    delay(deepIdle ? 20 : 5);
    return;
  }

  // ---- render (frame rate only affects smoothness, never timing) ----
  uint32_t frameMs = (g_state == State::IDLE) ? (dim ? 250 : 50) : 33;
  if (now - g_lastFrame < frameMs) {
    delay(2);
    return;
  }
  g_lastFrame = now;

  static bool otaSeen = false;
  if (net::otaProgress() >= 0) {
    if (!otaSeen) {  // first frame of an update: silence and full brightness
      otaSeen = true;
      audio::stopMusic();
      audio::clearVoice();
      M5.Display.setBrightness(cfg.brightActive);
    }
    ui::drawOta(net::otaProgress());
    ui::present();
    return;
  }

  switch (g_state) {
    case State::IDLE: ui::drawIdle({dim, g_remindKid}); break;
    case State::SELECT: ui::drawSelect(now - g_stateSince); break;
    case State::PREPARE: {
      uint32_t prepMs = cfg.prepareSeconds * 1000UL, el = now - g_stateSince;
      ui::drawPrepare(g_kid, el < prepMs ? prepMs - el : 0, prepMs);
      break;
    }
    case State::BRUSHING: {
      ui::BrushView v;
      v.kid = g_kid;
      v.elapsedMs = elapsedMs();
      v.totalMs = totalMs();
      v.zone = g_zone;
      v.popped = g_popped;
      memcpy(v.popAt, g_popAt, sizeof g_popAt);
      v.paused = g_paused;
      ui::drawBrushing(v);
      break;
    }
    case State::DONE: ui::drawDone({g_kid, now - g_stateSince, g_doneStreak, g_doneStars, g_doneGrew, g_doneCredit}); break;
    case State::SETTINGS: ui::drawSettings({audio::volume()}); break;
    case State::PHOTO: {
      uint32_t el = now - g_stateSince;
      if (!g_photoTaken)
        ui::drawPhoto(g_photoKid, kPhotoCountdownMs - min(el, kPhotoCountdownMs), false);
      else if (el < kPhotoCountdownMs + 150)
        ui::drawPhoto(g_photoKid, 0, true);  // flash
      else
        ui::drawSelect(0);  // show the new avatar among the others
      break;
    }
  }
  ui::present();
  if (g_wantShot) {
    g_wantShot = false;
    ui::dumpScreen(*g_shotOut);
  }
}
