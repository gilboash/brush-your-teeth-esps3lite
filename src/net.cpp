#include "net.h"
#include "camera.h"
#include "config.h"
#include "kids.h"
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <PubSubClient.h>
#include <WebServer.h>
#include "stats.h"
#include "web_page.h"
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_sntp.h>

namespace net {

static constexpr const char* kFwVersion = "2026.12.06h";

// ---------------------------------------------------------------- queues / shared
enum MsgType : uint8_t { MSG_STATE, MSG_SESSION, MSG_SNAPSHOT, MSG_DEVICE, MSG_AVATAR };
struct Msg {
  MsgType type;
  char id[16];
  KidState st;
  DeviceState dev;
  uint32_t duration;
  bool completed;
  uint8_t credit;
  uint8_t* data;  // MSG_AVATAR: malloc'd JPEG, ownership passes to the net task
  size_t len;
};

struct NetKid {
  char id[16];
  char name[64];
  char avatar[12];
  uint32_t color;
  uint16_t brushSec;  // effective (default already resolved)
};

static QueueHandle_t s_out = nullptr;  // app -> net
static QueueHandle_t s_in = nullptr;   // net -> app
static SemaphoreHandle_t s_kidsLock = nullptr;
static NetKid s_kidsShared[MAX_KIDS];
static int s_kidsSharedN = 0;
static volatile uint32_t s_kidsVersion = 0;

static volatile bool s_wifiUp = false, s_mqttUp = false, s_ntpFlag = false;
static volatile bool s_reassertOnline = false;
static volatile bool s_lowPower = false;
static volatile int s_otaProgress = -1;
static char s_ip[16] = "";

static WiFiClient s_tcp;
static PubSubClient s_mqtt(s_tcp);
static String s_devId;

// ---------------------------------------------------------------- net-task-owned
static NetKid s_k[MAX_KIDS];
static int s_kn = 0;
static uint32_t s_kidsSeen = 0;
static KidState s_state[MAX_KIDS];
static bool s_stateKnown[MAX_KIDS] = {}, s_stateDirty[MAX_KIDS] = {};
static constexpr int kPendingMax = 32;
static Msg s_pending[kPendingMax];
static int s_pendingHead = 0, s_pendingCount = 0;
static uint8_t* s_snap = nullptr;  // latest unsent snapshot
static size_t s_snapLen = 0;
static char s_snapId[16] = "";
static uint8_t* s_avatar = nullptr;  // latest unsent profile photo
static size_t s_avatarLen = 0;
static char s_avatarId[16] = "";
static DeviceState s_dev{-1, false, true};
static bool s_devKnown = false, s_devDirty = false;
static bool s_discoveryDirty = false;

static String topic(const String& tail) { return cfg.baseTopic + "/" + tail; }

// ---------------------------------------------------------------- local status page
// http://<hostname>.local/ : read-only, served from the net task, built from the same data the
// net task already holds for MQTT (no extra state, nothing new stored).
static WebServer s_web(80);
static int kidIdx(const char* id);

static String hhmm(uint16_t m) {
  char b[6];
  snprintf(b, sizeof b, "%02u:%02u", m / 60, m % 60);
  return b;
}

static bool localV4(uint8_t a, uint8_t b) {
  return a == 10 || (a == 172 && (b & 0xF0) == 16) || (a == 192 && b == 168) || a == 127 || (a == 169 && b == 254);
}

bool isLocalClient(const IPAddress& a) {
  if (a.type() == IPv4) return localV4(a[0], a[1]);
  bool mapped = true;  // ::ffff:a.b.c.d
  for (int i = 0; i < 10; i++) mapped &= a[i] == 0;
  if (mapped && a[10] == 0xFF && a[11] == 0xFF) return localV4(a[12], a[13]);
  if ((a[0] == 0xFE && (a[1] & 0xC0) == 0x80) || (a[0] & 0xFE) == 0xFC) return true;
  // Public IPv6 of a device on our own network: same /64 prefix as ours.
  IPAddress me = WiFi.globalIPv6();
  if (me.type() != IPv6 || me == IPAddress(IPv6)) return false;
  for (int i = 0; i < 8; i++)
    if (a[i] != me[i]) return false;
  return true;
}

// Refuses (403) requests from outside the home network. true = go on.
static bool webAllowed() {
  if (isLocalClient(s_web.client().remoteIP())) return true;
  s_web.send(403, "text/plain", "home network only");
  return false;
}

static void webState() {
  if (!webAllowed()) return;
  JsonDocument doc;
  SlotInfo cur = currentSlot();  // pure function of the clock + cfg: safe from this task
  doc["period"] = !cur.valid ? "unknown" : !cur.inWindow ? "between" : cur.evening ? "evening" : "morning";
  doc["times"]["morning"] = hhmm(cfg.morningStartMin) + "–" + hhmm(cfg.morningEndMin);
  doc["times"]["evening"] = hhmm(cfg.eveningStartMin) + "–" + hhmm(cfg.eveningEndMin);
  JsonArray kids = doc["kids"].to<JsonArray>();
  for (int i = 0; i < s_kn; i++) {
    JsonObject k = kids.add<JsonObject>();
    k["id"] = s_k[i].id;
    k["name"] = s_k[i].name;
    k["avatar"] = s_k[i].avatar;
    k["color"] = s_k[i].color;
    k["brush_seconds"] = s_k[i].brushSec;
    k["known"] = s_stateKnown[i];
    k["morning"] = s_state[i].morning;
    k["evening"] = s_state[i].evening;
    k["streak"] = s_state[i].streak;
    k["stars"] = s_state[i].stars;
    k["last_week"] = s_state[i].lastWeek;
  }
  JsonObject d = doc["device"].to<JsonObject>();
  d["battery"] = s_devKnown ? s_dev.battery : -1;
  d["usb_power"] = s_dev.usbPower;
  d["rssi"] = WiFi.RSSI();
  d["mqtt"] = s_mqtt.connected();
  d["version"] = kFwVersion;
  String out;
  serializeJson(doc, out);
  s_web.sendHeader("Cache-Control", "no-store");
  s_web.send(200, "application/json", out);
}

static void webNotFound() {
  if (!webAllowed()) return;
  String uri = s_web.uri();  // /avatar/<id>.jpg -> profile photo from the device's own storage
  if (uri.startsWith("/avatar/") && uri.endsWith(".jpg")) {
    String id = uri.substring(8, uri.length() - 4);
    fs::FS* f = storage::fs();
    if (kidIdx(id.c_str()) >= 0 && f && f->exists("/avatars/" + id + ".jpg")) {
      File file = f->open("/avatars/" + id + ".jpg", "r");
      s_web.sendHeader("Cache-Control", "no-cache");
      s_web.streamFile(file, "image/jpeg");
      file.close();
      return;
    }
  }
  s_web.send(404, "text/plain", "not found");
}

static void webBegin() {
  s_web.on("/", HTTP_GET, []() {
    if (webAllowed()) s_web.send(200, "text/html; charset=utf-8", WEB_PAGE);
  });
  s_web.on("/api/state", HTTP_GET, webState);
  s_web.onNotFound(webNotFound);
  s_web.begin();
  MDNS.addService("http", "tcp", 80);
  Serial.printf("[web] status page: http://%s.local/\n", cfg.hostname.c_str());
}
static int kidIdx(const char* id) {
  for (int i = 0; i < s_kn; i++)
    if (!strcmp(s_k[i].id, id)) return i;
  return -1;
}

// ---------------------------------------------------------------- publishing helpers
static void addDevice(JsonObject o) {
  JsonObject d = o["device"].to<JsonObject>();
  d["identifiers"].to<JsonArray>().add(s_devId);
  d["name"] = "טיימר צחצוח שיניים";
  d["manufacturer"] = "M5Stack";
  d["model"] = "CoreS3 Lite";
  d["sw_version"] = kFwVersion;
  o["availability_topic"] = topic("status");
}

static void publishJson(const String& t, JsonDocument& doc, bool retain) {
  String payload;
  serializeJson(doc, payload);
  s_mqtt.publish(t.c_str(), payload.c_str(), retain);
}

static bool publishBinary(const String& t, const uint8_t* data, size_t len, bool retain) {
  if (!s_mqtt.beginPublish(t.c_str(), len, retain)) return false;
  size_t sent = 0;
  while (sent < len) {  // stream in chunks; PubSubClient's own buffer isn't needed
    size_t n = min((size_t)2048, len - sent);
    if (s_mqtt.write(data + sent, n) != n) break;
    sent += n;
  }
  return s_mqtt.endPublish() && sent == len;
}

// One discovery entity. `comp`/`key` also define the topic, so removal can reuse them.
static String discTopic(const char* comp, const String& objId) {
  return String("homeassistant/") + comp + "/" + s_devId + "_" + objId + "/config";
}

// Per-kid entity list: [component, key]. Keep in sync with publishKid().
static const char* kKidEntities[][2] = {
    {"binary_sensor", "morning"}, {"binary_sensor", "evening"}, {"sensor", "streak"},
    {"sensor", "stars"},          {"sensor", "last_week"},      {"event", "session"},         {"image", "snapshot"},
    {"button", "remind"},         {"text", "name"},             {"select", "avatar"},
    {"select", "color"},          {"button", "photo"},          {"button", "remove"},
    {"number", "brush_time"},
};

static void publishKidConfigState(const NetKid& k) {
  JsonDocument doc;
  doc["name"] = k.name;
  doc["avatar"] = kids::avatarHe(k.avatar);
  doc["color"] = kids::colorHe(k.color);
  doc["brush_seconds"] = k.brushSec;
  publishJson(topic(String(k.id) + "/config"), doc, true);
}

static void publishKid(const NetKid& k) {
  String id = k.id, name = k.name;
  String uid = s_devId + "_" + id;
  String stateT = topic(id + "/state"), cfgT = topic(id + "/config");
  auto base = [&](JsonDocument& doc, const char* comp, const char* key, const String& label, const char* icon) {
    doc["name"] = name + " - " + label;
    doc["unique_id"] = uid + "_" + key;
    doc["default_entity_id"] = String(comp) + ".brushtimer_" + id + "_" + key;
    if (icon) doc["icon"] = icon;
    addDevice(doc.as<JsonObject>());
  };

  struct Bin { const char* key; const char* label; const char* icon; };
  for (auto& b : {Bin{"morning", "בוקר", "mdi:weather-sunny"}, Bin{"evening", "ערב", "mdi:weather-night"}}) {
    JsonDocument doc;
    base(doc, "binary_sensor", b.key, b.label, b.icon);
    doc["state_topic"] = stateT;
    doc["value_template"] = String("{{ value_json.") + b.key + " }}";
    doc["payload_on"] = "ON";
    doc["payload_off"] = "OFF";
    publishJson(discTopic("binary_sensor", id + "_" + b.key), doc, true);
  }
  for (auto& s : {Bin{"streak", "רצף", "mdi:fire"}, Bin{"stars", "כוכבים השבוע", "mdi:star"},
                  Bin{"last_week", "כוכבים בשבוע שעבר", "mdi:star-outline"}}) {
    JsonDocument doc;
    base(doc, "sensor", s.key, s.label, s.icon);
    doc["state_topic"] = stateT;
    doc["value_template"] = String("{{ value_json.") + s.key + " }}";
    doc["state_class"] = "measurement";
    publishJson(discTopic("sensor", id + "_" + s.key), doc, true);
  }
  {
    JsonDocument doc;
    base(doc, "event", "session", "צחצוח", "mdi:toothbrush");
    doc["state_topic"] = topic(id + "/event");
    JsonArray types = doc["event_types"].to<JsonArray>();
    types.add("completed");
    types.add("aborted");
    publishJson(discTopic("event", id + "_session"), doc, true);
  }
  if (cam::present()) {
    JsonDocument doc;
    base(doc, "image", "snapshot", "תמונה", "mdi:camera");
    doc["image_topic"] = topic(id + "/snapshot");
    doc["content_type"] = "image/jpeg";
    publishJson(discTopic("image", id + "_snapshot"), doc, true);
  }
  {
    JsonDocument doc;
    base(doc, "button", "remind", "תזכורת", "mdi:bell-ring");
    doc["command_topic"] = topic("cmd/remind");
    doc["payload_press"] = id;
    publishJson(discTopic("button", id + "_remind"), doc, true);
  }
  // ---- profile management (entity_category: config) ----
  {
    JsonDocument doc;
    base(doc, "text", "name", "שם", "mdi:rename");
    doc["command_topic"] = topic("cmd/" + id + "/name");
    doc["state_topic"] = cfgT;
    doc["value_template"] = "{{ value_json.name }}";
    doc["min"] = 1;
    doc["max"] = 16;
    doc["entity_category"] = "config";
    publishJson(discTopic("text", id + "_name"), doc, true);
  }
  {
    JsonDocument doc;
    base(doc, "select", "avatar", "דמות", "mdi:emoticon-happy-outline");
    doc["command_topic"] = topic("cmd/" + id + "/avatar");
    doc["state_topic"] = cfgT;
    doc["value_template"] = "{{ value_json.avatar }}";
    JsonArray opts = doc["options"].to<JsonArray>();
    for (int i = 0; i < kids::kAvatarCount; i++) opts.add(kids::kAvatars[i].he);
    doc["entity_category"] = "config";
    publishJson(discTopic("select", id + "_avatar"), doc, true);
  }
  {
    JsonDocument doc;
    base(doc, "select", "color", "צבע", "mdi:palette");
    doc["command_topic"] = topic("cmd/" + id + "/color");
    doc["state_topic"] = cfgT;
    doc["value_template"] = "{{ value_json.color }}";
    JsonArray opts = doc["options"].to<JsonArray>();
    for (int i = 0; i < kids::kColorCount; i++) opts.add(kids::kColors[i].he);
    doc["entity_category"] = "config";
    publishJson(discTopic("select", id + "_color"), doc, true);
  }
  {
    JsonDocument doc;
    base(doc, "number", "brush_time", "זמן צחצוח", "mdi:timer-outline");
    doc["command_topic"] = topic("cmd/" + id + "/brush_seconds");
    doc["state_topic"] = cfgT;
    doc["value_template"] = "{{ value_json.brush_seconds }}";
    doc["min"] = 40;
    doc["max"] = 300;
    doc["step"] = 20;  // 4 zones of whole 5 s steps
    doc["mode"] = "slider";
    doc["unit_of_measurement"] = "s";
    doc["device_class"] = "duration";
    doc["entity_category"] = "config";
    publishJson(discTopic("number", id + "_brush_time"), doc, true);
  }
  if (cam::present()) {
    JsonDocument doc;
    base(doc, "button", "photo", "צילום תמונת פרופיל", "mdi:camera-account");
    doc["command_topic"] = topic("cmd/photo");
    doc["payload_press"] = id;
    doc["entity_category"] = "config";
    publishJson(discTopic("button", id + "_photo"), doc, true);
  }
  {
    JsonDocument doc;
    base(doc, "button", "remove", "הסרה", "mdi:account-remove");
    doc["command_topic"] = topic("cmd/remove");
    doc["payload_press"] = id;
    doc["entity_category"] = "config";
    publishJson(discTopic("button", id + "_remove"), doc, true);
  }
  publishKidConfigState(k);
}

// Kid removed: delete its HA entities (empty retained discovery) and its retained data.
static void unpublishKid(const char* id) {
  for (auto& e : kKidEntities) s_mqtt.publish(discTopic(e[0], String(id) + "_" + e[1]).c_str(), "", true);
  for (const char* t : {"state", "snapshot", "avatar", "config"})
    s_mqtt.publish(topic(String(id) + "/" + t).c_str(), "", true);
  Serial.printf("[mqtt] removed kid %s from HA\n", id);
}

static void publishDeviceDiscovery() {
  String stateT = topic("device");
  struct S { const char* comp; const char* key; const char* name; const char* dc; const char* unit; const char* tpl; bool diag; };
  const S list[] = {
      {"sensor", "battery", "סוללה", "battery", "%", "{{ value_json.battery }}", false},
      {"binary_sensor", "charging", "בטעינה", "battery_charging", nullptr, "{{ 'ON' if value_json.charging else 'OFF' }}", true},
      {"binary_sensor", "power", "חשמל", "plug", nullptr, "{{ 'ON' if value_json.usb_power else 'OFF' }}", false},
      {"sensor", "wifi_signal", "עוצמת Wi-Fi", "signal_strength", "dBm", "{{ value_json.rssi }}", true},
  };
  for (auto& e : list) {
    JsonDocument doc;
    doc["name"] = e.name;
    doc["unique_id"] = s_devId + "_" + e.key;
    doc["default_entity_id"] = String(e.comp) + ".brushtimer_" + e.key;
    doc["state_topic"] = stateT;
    doc["value_template"] = e.tpl;
    doc["device_class"] = e.dc;
    if (e.unit) {
      doc["unit_of_measurement"] = e.unit;
      doc["state_class"] = "measurement";
    }
    if (e.diag) doc["entity_category"] = "diagnostic";
    addDevice(doc.as<JsonObject>());
    publishJson(discTopic(e.comp, e.key), doc, true);
  }
  {  // "add a kid": type a name and press enter
    JsonDocument doc;
    doc["name"] = "הוספת ילד";
    doc["unique_id"] = s_devId + "_add_kid";
    doc["default_entity_id"] = "text.brushtimer_add_kid";
    doc["command_topic"] = topic("cmd/add");
    doc["state_topic"] = topic("device");
    doc["value_template"] = "{{ '' }}";
    doc["min"] = 0;
    doc["max"] = 16;
    doc["icon"] = "mdi:account-plus";
    doc["entity_category"] = "config";
    addDevice(doc.as<JsonObject>());
    publishJson(discTopic("text", "add_kid"), doc, true);
  }
}

static void publishDiscovery() {
  publishDeviceDiscovery();
  for (int i = 0; i < s_kn; i++) publishKid(s_k[i]);
}

static void sendDevice() {
  JsonDocument doc;
  if (s_dev.battery >= 0) doc["battery"] = s_dev.battery;
  doc["charging"] = s_dev.charging;
  doc["usb_power"] = s_dev.usbPower;
  doc["rssi"] = WiFi.RSSI();
  doc["ip"] = WiFi.localIP().toString();
  doc["uptime_s"] = millis() / 1000;
  doc["version"] = kFwVersion;
  doc["kids"] = s_kn;
  publishJson(topic("device"), doc, true);
}

static void sendState(int i) {
  JsonDocument doc;
  doc["morning"] = s_state[i].morning ? "ON" : "OFF";
  doc["evening"] = s_state[i].evening ? "ON" : "OFF";
  doc["streak"] = s_state[i].streak;
  doc["stars"] = s_state[i].stars;
  doc["last_week"] = s_state[i].lastWeek;
  publishJson(topic(String(s_k[i].id) + "/state"), doc, true);
}

static bool sendSession(const Msg& m) {
  JsonDocument doc;
  doc["event_type"] = m.completed ? "completed" : "aborted";
  doc["kid"] = m.id;
  doc["duration"] = m.duration;
  if (m.completed) {
    static const char* kCredit[] = {"none", "star", "bonus"};
    doc["credit"] = kCredit[min<uint8_t>(m.credit, 2)];
  }
  String payload;
  serializeJson(doc, payload);
  return s_mqtt.publish(topic(String(m.id) + "/event").c_str(), payload.c_str(), false);
}

// ---------------------------------------------------------------- kid list changes
// Take the UI's new snapshot: keep per-kid state by id, drop removed kids from HA.
static void applyKidsSnapshot() {
  NetKid fresh[MAX_KIDS];
  int n;
  xSemaphoreTake(s_kidsLock, portMAX_DELAY);
  n = s_kidsSharedN;
  memcpy(fresh, s_kidsShared, sizeof fresh);
  s_kidsSeen = s_kidsVersion;
  xSemaphoreGive(s_kidsLock);

  KidState st[MAX_KIDS];
  bool known[MAX_KIDS] = {}, dirty[MAX_KIDS] = {};
  for (int i = 0; i < n; i++) {
    int old = kidIdx(fresh[i].id);
    if (old >= 0) {
      st[i] = s_state[old];
      known[i] = s_stateKnown[old];
      dirty[i] = s_stateDirty[old];
    }
  }
  if (s_mqtt.connected())
    for (int o = 0; o < s_kn; o++) {
      bool still = false;
      for (int i = 0; i < n; i++) still |= !strcmp(fresh[i].id, s_k[o].id);
      if (!still) unpublishKid(s_k[o].id);
    }
  memcpy(s_k, fresh, sizeof fresh);
  s_kn = n;
  memcpy(s_state, st, sizeof st);
  memcpy(s_stateKnown, known, sizeof known);
  memcpy(s_stateDirty, dirty, sizeof dirty);
  s_discoveryDirty = true;
  s_devDirty = s_devKnown;
}

// ---------------------------------------------------------------- incoming
static void sendCmd(CmdType t, const char* id, const char* arg) {
  Command c{};
  c.type = t;
  strlcpy(c.id, id ? id : "", sizeof c.id);
  strlcpy(c.arg, arg ? arg : "", sizeof c.arg);
  xQueueSend(s_in, &c, 0);
}

static void onAvatar(const String& id, const uint8_t* data, unsigned len) {
  if (kidIdx(id.c_str()) < 0) return;
  fs::FS* f = storage::fs();
  if (!f) return;
  String path = "/avatars/" + id + ".jpg";
  if (!len) {  // cleared on the broker
    if (f->exists(path)) {
      f->remove(path);
      sendCmd(CMD_AVATAR_FILE, id.c_str(), "");
    }
    return;
  }
  if (f->exists(path)) {  // same photo we already have (e.g. retained copy on every reconnect)
    File cur = f->open(path, "r");
    size_t sz = cur.size();
    cur.close();
    if (sz == len) return;
  }
  if (!f->exists("/avatars")) f->mkdir("/avatars");
  File out = f->open(path, "w");
  if (!out) return;
  out.write(data, len);
  out.close();
  Serial.printf("[mqtt] avatar %s restored from broker (%u bytes)\n", id.c_str(), len);
  sendCmd(CMD_AVATAR_FILE, id.c_str(), "");
}

static void onMessage(char* t, byte* payload, unsigned int len) {
  String tp(t);
  String base = cfg.baseTopic + "/";
  if (tp.endsWith("/avatar") && tp.startsWith(base) && tp.indexOf("/cmd/") < 0) {  // binary JPEG
    onAvatar(tp.substring(base.length(), tp.length() - 7), payload, len);
    return;
  }
  String p;
  p.reserve(len);
  for (unsigned i = 0; i < len; i++) p += (char)payload[i];
  p.trim();
  // A connection that died without a clean disconnect (reset, power cut) has its
  // last-will "offline" published by the broker up to 1.5x keepalive later, which
  // can land after this session already said "online". Seeing our own status as
  // "offline" while connected means exactly that: say "online" again.
  if (tp == topic("status")) {
    if (p == "offline") s_reassertOnline = true;
    return;
  }
  String cmdBase = topic("cmd/");
  if (!tp.startsWith(cmdBase)) return;
  String tail = tp.substring(cmdBase.length());

  if (tail == "remind") {
    String id;
    for (int i = 0; i < s_kn; i++)
      if (p == s_k[i].id || p == String(i + 1)) id = s_k[i].id;
    sendCmd(CMD_REMIND, id.c_str(), "");
  } else if (tail == "add") {
    if (p.length()) sendCmd(CMD_ADD, "", p.c_str());
  } else if (tail == "remove") {
    sendCmd(CMD_REMOVE, p.c_str(), "");
  } else if (tail == "photo") {
    sendCmd(CMD_PHOTO, p.c_str(), "");
  } else {
    int slash = tail.indexOf('/');
    if (slash <= 0) return;
    String id = tail.substring(0, slash), what = tail.substring(slash + 1);
    if (what == "name") sendCmd(CMD_RENAME, id.c_str(), p.c_str());
    else if (what == "avatar") sendCmd(CMD_AVATAR, id.c_str(), p.c_str());
    else if (what == "color") sendCmd(CMD_COLOR, id.c_str(), p.c_str());
    else if (what == "brush_seconds") sendCmd(CMD_BRUSH_TIME, id.c_str(), p.c_str());
  }
}

// ---------------------------------------------------------------- task
static void drainQueue() {
  Msg m;
  while (xQueueReceive(s_out, &m, 0) == pdTRUE) {
    switch (m.type) {
      case MSG_SNAPSHOT: {
        uint8_t* jpg = nullptr;
        size_t len = 0;
        uint32_t t0 = millis();
        if (cam::captureJpeg(&jpg, &len)) {
          free(s_snap);  // keep only the newest photo
          s_snap = jpg;
          s_snapLen = len;
          strlcpy(s_snapId, m.id, sizeof s_snapId);
          Serial.printf("[cam] snapshot %u bytes in %lu ms\n", (unsigned)len, millis() - t0);
        }
        break;
      }
      case MSG_AVATAR:
        free(s_avatar);
        s_avatar = m.data;
        s_avatarLen = m.len;
        strlcpy(s_avatarId, m.id, sizeof s_avatarId);
        break;
      case MSG_DEVICE:
        s_dev = m.dev;
        s_devKnown = true;
        s_devDirty = true;
        break;
      case MSG_STATE: {
        int i = kidIdx(m.id);
        if (i < 0) break;
        s_state[i] = m.st;
        s_stateKnown[i] = true;
        s_stateDirty[i] = true;
        break;
      }
      case MSG_SESSION:
        if (s_pendingCount == kPendingMax) {  // drop oldest
          s_pendingHead = (s_pendingHead + 1) % kPendingMax;
          s_pendingCount--;
        }
        s_pending[(s_pendingHead + s_pendingCount) % kPendingMax] = m;
        s_pendingCount++;
        break;
    }
  }
}

static void task(void*) {
  WiFi.mode(WIFI_STA);
  // IPv6 link-local too, so mDNS also answers AAAA for <hostname>.local: otherwise browsers on
  // macOS wait ~5 s for an IPv6 answer before falling back to IPv4.
  WiFi.enableIPv6();
  WiFi.setHostname(cfg.hostname.c_str());
  WiFi.setSleep(false);  // mains powered: no modem sleep -> low latency, reliable OTA/MQTT
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPass.c_str());
  bool ntpStarted = false, otaStarted = false;
  uint32_t lastMqttTry = 0;
  uint32_t retryMs = 5000;  // backs off to 5 min on repeated failures (e.g. bad credentials)

  for (;;) {
    if (s_kidsSeen != s_kidsVersion) applyKidsSnapshot();
    drainQueue();

    bool up = WiFi.status() == WL_CONNECTED;
    if (up != s_wifiUp)
      Serial.printf("[wifi] %s %s rssi=%d\n", up ? "connected" : "disconnected",
                    up ? WiFi.localIP().toString().c_str() : "", up ? WiFi.RSSI() : 0);
    s_wifiUp = up;
    if (s_wifiUp) {
      strlcpy(s_ip, WiFi.localIP().toString().c_str(), sizeof s_ip);
      if (!otaStarted && cfg.otaPassword.length()) {
        otaStarted = true;
        ArduinoOTA.setHostname(cfg.hostname.c_str());  // also starts mDNS: <hostname>.local
        ArduinoOTA.setPassword(cfg.otaPassword.c_str());
        ArduinoOTA.setRebootOnSuccess(true);
        ArduinoOTA.onStart([]() {
          s_otaProgress = 0;
          Serial.printf("[ota] start (%s)\n", ArduinoOTA.getCommand() == U_FLASH ? "firmware" : "filesystem");
        });
        ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
          s_otaProgress = total ? done * 100 / total : 0;
        });
        ArduinoOTA.onEnd([]() { Serial.println("[ota] done, rebooting"); });
        ArduinoOTA.onError([](ota_error_t e) {
          Serial.printf("[ota] error %u\n", e);
          s_otaProgress = -1;
        });
        ArduinoOTA.begin();
        MDNS.addService("brushtimer", "tcp", 2323);
        webBegin();
        Serial.printf("[ota] ready: %s.local\n", cfg.hostname.c_str());
      }
      if (!ntpStarted) {
        configTzTime(cfg.timezone.c_str(), "pool.ntp.org", "time.google.com");
        ntpStarted = true;
      }
      static bool ntpReported = false;
      if (!ntpReported && sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
        ntpReported = true;
        s_ntpFlag = true;
        Serial.println("[ntp] synced");
      }

      // A user without a password would only fail auth over and over: skip until configured.
      bool credsOk = !cfg.mqttUser.length() || cfg.mqttPass.length();
      if (cfg.mqttHost.length() && credsOk && !s_mqtt.connected() && millis() - lastMqttTry > retryMs) {
        lastMqttTry = millis();
        s_mqtt.setServer(cfg.mqttHost.c_str(), cfg.mqttPort);
        // Stable client id: on reconnect the broker immediately replaces the stale
        // session from before a reset instead of timing it out ~45 s later.
        String will = topic("status");
        bool ok = cfg.mqttUser.length()
                      ? s_mqtt.connect(s_devId.c_str(), cfg.mqttUser.c_str(), cfg.mqttPass.c_str(),
                                       will.c_str(), 0, true, "offline")
                      : s_mqtt.connect(s_devId.c_str(), will.c_str(), 0, true, "offline");
        retryMs = ok ? 5000 : min<uint32_t>(retryMs * 2, 300000);
        if (ok) {
          Serial.println("[mqtt] connected");
          s_mqtt.publish(will.c_str(), "online", true);
          s_mqtt.subscribe(topic("cmd/#").c_str());
          s_mqtt.subscribe(will.c_str());
          s_mqtt.subscribe(topic("+/avatar").c_str());  // retained profile photos (restore after reflash)
          s_discoveryDirty = true;
          for (int i = 0; i < s_kn; i++) s_stateDirty[i] = s_stateKnown[i];
          s_devDirty = s_devKnown;
        } else {
          Serial.printf("[mqtt] connect failed rc=%d\n", s_mqtt.state());
        }
      }
    } else {
      s_ip[0] = 0;
    }

    static bool sleepOn = false;
    if (s_lowPower != sleepOn) {  // battery saver: modem sleep only while on battery
      sleepOn = s_lowPower;
      WiFi.setSleep(sleepOn);
      Serial.printf("[net] wifi modem sleep %s\n", sleepOn ? "on (battery)" : "off (usb)");
    }
    if (otaStarted) {
      ArduinoOTA.handle();
      s_web.handleClient();
    }
    s_mqttUp = s_mqtt.connected();
    if (s_mqttUp) {
      s_mqtt.loop();
      if (s_reassertOnline) {
        s_reassertOnline = false;
        s_mqtt.publish(topic("status").c_str(), "online", true);
        Serial.println("[mqtt] stale 'offline' will seen -> re-published 'online'");
      }
      if (s_discoveryDirty) {
        s_discoveryDirty = false;
        publishDiscovery();
      }
      for (int i = 0; i < s_kn; i++)
        if (s_stateDirty[i]) {
          sendState(i);
          s_stateDirty[i] = false;
        }
      if (s_devDirty) {
        sendDevice();
        s_devDirty = false;
      }
      if (s_snap && kidIdx(s_snapId) >= 0) {
        bool ok = publishBinary(topic(String(s_snapId) + "/snapshot"), s_snap, s_snapLen, true);
        Serial.printf("[mqtt] snapshot %s (%u bytes) %s\n", s_snapId, (unsigned)s_snapLen, ok ? "sent" : "FAILED");
        if (ok) {
          free(s_snap);
          s_snap = nullptr;
        }
      }
      if (s_avatar && kidIdx(s_avatarId) >= 0) {
        bool ok = publishBinary(topic(String(s_avatarId) + "/avatar"), s_avatar, s_avatarLen, true);
        Serial.printf("[mqtt] avatar %s (%u bytes) %s\n", s_avatarId, (unsigned)s_avatarLen, ok ? "sent" : "FAILED");
        if (ok) {
          free(s_avatar);
          s_avatar = nullptr;
        }
      }
      while (s_pendingCount > 0 && sendSession(s_pending[s_pendingHead])) {
        s_pendingHead = (s_pendingHead + 1) % kPendingMax;
        s_pendingCount--;
      }
    }
    static uint32_t lastBeat = 0, loops = 0;
    loops++;
    if (millis() - lastBeat > 60000) {
      lastBeat = millis();
      Serial.printf("[net] t=%lus wifi=%d mqtt=%d rc=%d retry=%lus pend=%d kids=%d loops=%lu heap=%u\n",
                    millis() / 1000, (int)s_wifiUp, (int)s_mqtt.connected(), s_mqtt.state(), retryMs / 1000,
                    s_pendingCount, s_kn, loops, (unsigned)ESP.getFreeHeap());
    }
    vTaskDelay(pdMS_TO_TICKS(s_otaProgress >= 0 ? 1 : 50));
  }
}

// ---------------------------------------------------------------- API (UI thread)
bool configured() { return cfg.wifiSsid.length() > 0; }

void syncKids() {
  if (!s_kidsLock) return;
  xSemaphoreTake(s_kidsLock, portMAX_DELAY);
  s_kidsSharedN = cfg.kidCount;
  for (int i = 0; i < cfg.kidCount; i++) {
    strlcpy(s_kidsShared[i].id, cfg.kids[i].id.c_str(), sizeof s_kidsShared[i].id);
    strlcpy(s_kidsShared[i].name, cfg.kids[i].name.c_str(), sizeof s_kidsShared[i].name);
    strlcpy(s_kidsShared[i].avatar, cfg.kids[i].avatar.c_str(), sizeof s_kidsShared[i].avatar);
    s_kidsShared[i].color = cfg.kids[i].color;
    s_kidsShared[i].brushSec = kidBrushSeconds(i);
  }
  s_kidsVersion++;
  xSemaphoreGive(s_kidsLock);
}

void begin() {
  s_out = xQueueCreate(16, sizeof(Msg));
  s_in = xQueueCreate(8, sizeof(Command));
  s_kidsLock = xSemaphoreCreateMutex();
  syncKids();
  if (!configured()) {
    Serial.println("[net] no Wi-Fi configured; running offline");
    return;
  }
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char buf[24];
  snprintf(buf, sizeof buf, "brushtimer_%02x%02x%02x", mac[3], mac[4], mac[5]);
  s_devId = buf;
  s_mqtt.setBufferSize(24 * 1024);  // incoming retained profile photos must fit in one message
  s_mqtt.setSocketTimeout(3);
  s_mqtt.setKeepAlive(30);
  s_mqtt.setCallback(onMessage);
  xTaskCreatePinnedToCore(task, "net", 8192, nullptr, 1, nullptr, 0);
}

static void enqueue(MsgType t, const String& id, const KidState& st, const DeviceState& d, uint32_t dur,
                    bool completed, uint8_t* data = nullptr, size_t len = 0, uint8_t credit = 0) {
  if (!s_out) {
    free(data);
    return;
  }
  Msg m{};
  m.type = t;
  strlcpy(m.id, id.c_str(), sizeof m.id);
  m.st = st;
  m.dev = d;
  m.duration = dur;
  m.completed = completed;
  m.credit = credit;
  m.data = data;
  m.len = len;
  if (xQueueSend(s_out, &m, 0) != pdTRUE) free(data);
}

void publishState(const String& id, const KidState& st) { enqueue(MSG_STATE, id, st, {}, 0, false); }
void publishSession(const String& id, uint32_t d, bool c, uint8_t credit) {
  enqueue(MSG_SESSION, id, {}, {}, d, c, nullptr, 0, credit);
}
void publishDevice(const DeviceState& d) { enqueue(MSG_DEVICE, "", {}, d, 0, false); }
void requestSnapshot(const String& id) {
  if (cam::present()) enqueue(MSG_SNAPSHOT, id, {}, {}, 0, false);
}
void publishAvatar(const String& id, uint8_t* jpg, size_t len) { enqueue(MSG_AVATAR, id, {}, {}, 0, false, jpg, len); }

void injectCommand(const Command& c) {
  if (s_in) xQueueSend(s_in, &c, 0);
}
bool pollCommand(Command& out) { return s_in && xQueueReceive(s_in, &out, 0) == pdTRUE; }
bool takeNtpSynced() {
  if (!s_ntpFlag) return false;
  s_ntpFlag = false;
  return true;
}
void setLowPower(bool on) { s_lowPower = on; }
int otaProgress() { return s_otaProgress; }
bool wifiUp() { return s_wifiUp; }
bool mqttUp() { return s_mqttUp; }
String ip() { return String(s_ip); }
}  // namespace net
