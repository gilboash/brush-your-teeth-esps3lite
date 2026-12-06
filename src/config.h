#pragma once
#include <Arduino.h>
#include <FS.h>

static constexpr int MAX_KIDS = 6;

struct KidConfig {
  String id;        // ascii slug, used for NVS keys, MQTT topics and asset names
  String name;      // display name (only drawn if ASCII; use /img/<id>_name.png for Hebrew)
  uint32_t color;   // 0xRRGGBB
  String avatar;    // bear | bunny | cat | frog | owl
  uint16_t brushSeconds = 0;  // 0 = use the global brush_seconds
};

struct Config {
  KidConfig kids[MAX_KIDS];
  int kidCount = 0;

  String wifiSsid, wifiPass;
  String mqttHost, mqttUser, mqttPass;
  uint16_t mqttPort = 1883;
  String baseTopic = "brushtimer";
  String timezone = "UTC0";  // POSIX TZ string

  // Brushing windows, minutes after midnight. Outside them a session only earns the bonus star.
  // Before morning_start belongs to the previous logical day.
  uint16_t morningStartMin = 4 * 60;
  uint16_t morningEndMin = 11 * 60;
  uint16_t eveningStartMin = 17 * 60;
  uint16_t eveningEndMin = 23 * 60 + 30;  // may be past midnight (< morning_start), e.g. 00:30

  uint16_t brushSeconds = 80;   // default per-kid time, split into 4 equal zones
  uint16_t prepareSeconds = 10; // "get ready" countdown before brushing (0 = off)
  uint16_t idleDimSeconds = 30;   // no movement -> dim
  uint16_t idleOffSeconds = 120;  // no movement -> backlight off
  uint16_t doneReturnSeconds = 20;
  uint8_t volume = 160;
  uint8_t brightActive = 200;
  uint8_t brightDim = 12;
  uint16_t proxThreshold = 80;  // PS counts above baseline that count as a wave
  bool snapshotEnabled = true;  // camera photo mid-session -> HA image entity
  uint16_t snapshotAtSec = 45;
  String otaPassword;           // empty = OTA and network console disabled
  String hostname = "brushtimer";
};

extern Config cfg;

// Storage: SD card if present, otherwise LittleFS on flash.
namespace storage {
bool begin();
fs::FS* fs();
const char* name();
}

void loadConfig();

// Session length for kid i (its own value, or the global default).
inline uint16_t kidBrushSeconds(int i) {
  return (i >= 0 && i < cfg.kidCount && cfg.kids[i].brushSeconds) ? cfg.kids[i].brushSeconds : cfg.brushSeconds;
}
