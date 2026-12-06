#include "config.h"
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>
#include <M5Unified.h>

Config cfg;

namespace storage {
static fs::FS* s_fs = nullptr;
static const char* s_name = "none";

bool begin() {
  // CoreS3: microSD shares the SPI bus with the LCD, CS = GPIO4.
  // Not every CoreS3 Lite has the slot populated, so fall back to LittleFS.
  if (SD.begin(GPIO_NUM_4, SPI, 25000000) && SD.cardType() != CARD_NONE &&
      SD.exists("/config.json")) {
    s_fs = &SD;
    s_name = "SD";
    return true;
  }
  if (LittleFS.begin(true)) {
    s_fs = &LittleFS;
    s_name = "LittleFS";
    return true;
  }
  return false;
}
fs::FS* fs() { return s_fs; }
const char* name() { return s_name; }
}  // namespace storage

static uint16_t parseHHMM(const char* s, uint16_t def) {
  if (!s) return def;
  int h, m;
  if (sscanf(s, "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59) return def;
  return h * 60 + m;
}

static uint32_t parseColor(const char* s, uint32_t def) {
  if (!s || s[0] != '#' || strlen(s) != 7) return def;
  return strtoul(s + 1, nullptr, 16);
}

static const uint32_t kDefaultColors[MAX_KIDS] = {0xFF4FA3, 0x2FA8FF, 0x44D16A, 0xFFB020};
static const char* kDefaultAvatars[MAX_KIDS] = {"bunny", "bear", "frog", "cat"};

static void setDefaultKids() {
  cfg.kidCount = 2;
  for (int i = 0; i < 2; i++) {
    cfg.kids[i].id = String("kid") + (i + 1);
    cfg.kids[i].name = String("Kid ") + (i + 1);
    cfg.kids[i].color = kDefaultColors[i];
    cfg.kids[i].avatar = kDefaultAvatars[i];
  }
}

void loadConfig() {
  setDefaultKids();
  fs::FS* f = storage::fs();
  if (!f || !f->exists("/config.json")) {
    Serial.println("[cfg] no /config.json, using defaults");
    return;
  }
  File file = f->open("/config.json", "r");
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, file);
  file.close();
  if (err) {
    Serial.printf("[cfg] JSON error: %s, using defaults\n", err.c_str());
    return;
  }

  JsonArray kids = doc["kids"].as<JsonArray>();
  if (!kids.isNull() && kids.size() > 0) {
    cfg.kidCount = 0;
    for (JsonObject k : kids) {
      if (cfg.kidCount >= MAX_KIDS) break;
      int i = cfg.kidCount++;
      KidConfig& kc = cfg.kids[i];
      kc.id = k["id"] | (String("kid") + (i + 1)).c_str();
      kc.name = k["name"] | kc.id.c_str();
      kc.color = parseColor(k["color"], kDefaultColors[i]);
      kc.avatar = k["avatar"] | kDefaultAvatars[i];
      int bs = k["brush_seconds"] | 0;
      kc.brushSeconds = bs ? constrain(bs, 20, 600) : 0;
    }
  }

  cfg.wifiSsid = doc["wifi"]["ssid"] | "";
  cfg.wifiPass = doc["wifi"]["password"] | "";
  cfg.mqttHost = doc["mqtt"]["host"] | "";
  cfg.mqttPort = doc["mqtt"]["port"] | 1883;
  cfg.mqttUser = doc["mqtt"]["user"] | "";
  cfg.mqttPass = doc["mqtt"]["password"] | "";
  cfg.baseTopic = doc["mqtt"]["base_topic"] | "brushtimer";
  cfg.timezone = doc["timezone"] | "UTC0";
  cfg.morningStartMin = parseHHMM(doc["times"]["morning_start"], cfg.morningStartMin);
  cfg.morningEndMin = parseHHMM(doc["times"]["morning_end"], cfg.morningEndMin);
  cfg.eveningStartMin = parseHHMM(doc["times"]["evening_start"], cfg.eveningStartMin);
  cfg.eveningEndMin = parseHHMM(doc["times"]["evening_end"], cfg.eveningEndMin);
  cfg.brushSeconds = constrain((int)(doc["brush_seconds"] | 80), 20, 600);
  cfg.prepareSeconds = constrain((int)(doc["prepare_seconds"] | 10), 0, 60);
  cfg.idleDimSeconds = doc["idle_dim_seconds"] | 30;
  cfg.idleOffSeconds = doc["idle_off_seconds"] | 120;
  cfg.doneReturnSeconds = doc["done_return_seconds"] | 20;
  cfg.volume = doc["volume"] | 160;
  cfg.brightActive = doc["brightness"] | 200;
  cfg.brightDim = doc["brightness_dim"] | 12;
  cfg.proxThreshold = doc["proximity_threshold"] | 80;
  cfg.snapshotEnabled = doc["snapshot"]["enabled"] | true;
  cfg.snapshotAtSec = doc["snapshot"]["at_seconds"] | 45;
  cfg.otaPassword = doc["ota_password"] | "";
  cfg.hostname = doc["hostname"] | "brushtimer";
  Serial.printf("[cfg] loaded: %d kids, wifi='%s', mqtt='%s'\n", cfg.kidCount,
                cfg.wifiSsid.c_str(), cfg.mqttHost.c_str());
}
