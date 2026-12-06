#include "kids.h"
#include <ArduinoJson.h>
#include <Preferences.h>

namespace kids {

const Choice kAvatars[] = {
    {"bear", "דוב", 0},  {"bunny", "ארנב", 0}, {"cat", "חתול", 0},
    {"frog", "צפרדע", 0}, {"owl", "ינשוף", 0}, {"photo", "תמונה", 0},
};
const int kAvatarCount = sizeof(kAvatars) / sizeof(kAvatars[0]);

const Choice kColors[] = {
    {"blue", "כחול", 0x2FA8FF},   {"green", "ירוק", 0x44D16A},  {"orange", "כתום", 0xFF8A2F},
    {"pink", "ורוד", 0xFF4FA3},   {"purple", "סגול", 0xA066FF}, {"red", "אדום", 0xF0444C},
    {"yellow", "צהוב", 0xF5C518}, {"teal", "טורקיז", 0x1FC8B8},
};
const int kColorCount = sizeof(kColors) / sizeof(kColors[0]);

static Preferences s_prefs;

String cleanName(const String& raw) {
  String n = raw;
  n.trim();
  // keep it short enough to fit a select-screen column; UTF-8 safe cut
  size_t bytes = 0, chars = 0;
  while (bytes < n.length() && chars < 16) {
    uint8_t c = n[bytes];
    bytes += (c < 0x80) ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : 4;
    chars++;
  }
  return n.substring(0, min(bytes, (size_t)n.length()));
}

int indexOf(const String& id) {
  for (int i = 0; i < cfg.kidCount; i++)
    if (cfg.kids[i].id == id) return i;
  return -1;
}

const char* avatarHe(const String& key) {
  for (int i = 0; i < kAvatarCount; i++)
    if (key == kAvatars[i].key) return kAvatars[i].he;
  return kAvatars[0].he;
}

const char* colorHe(uint32_t rgb) {
  int best = 0;
  long bestD = LONG_MAX;
  for (int i = 0; i < kColorCount; i++) {
    long dr = (long)((rgb >> 16) & 0xFF) - ((kColors[i].rgb >> 16) & 0xFF);
    long dg = (long)((rgb >> 8) & 0xFF) - ((kColors[i].rgb >> 8) & 0xFF);
    long db = (long)(rgb & 0xFF) - (kColors[i].rgb & 0xFF);
    long d = dr * dr + dg * dg + db * db;
    if (d < bestD) { bestD = d; best = i; }
  }
  return kColors[best].he;
}

void save() {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (int i = 0; i < cfg.kidCount; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["id"] = cfg.kids[i].id;
    o["name"] = cfg.kids[i].name;
    o["color"] = cfg.kids[i].color;
    o["avatar"] = cfg.kids[i].avatar;
    if (cfg.kids[i].brushSeconds) o["brush_seconds"] = cfg.kids[i].brushSeconds;
  }
  String out;
  serializeJson(doc, out);
  s_prefs.putString("list", out);
  Serial.printf("[kids] saved %d kids to NVS\n", cfg.kidCount);
}

void begin() {
  s_prefs.begin("kids", false);
  String js = s_prefs.getString("list", "");
  if (!js.length()) return;  // never edited from HA: keep config.json kids
  JsonDocument doc;
  if (deserializeJson(doc, js)) return;
  int n = 0;
  for (JsonObject o : doc.as<JsonArray>()) {
    if (n >= MAX_KIDS) break;
    KidConfig& k = cfg.kids[n++];
    k.id = o["id"] | (String("kid") + n).c_str();
    k.name = o["name"] | k.id.c_str();
    k.color = o["color"] | 0x2FA8FF;
    k.avatar = o["avatar"] | "bear";
    int bs = o["brush_seconds"] | 0;
    k.brushSeconds = bs ? constrain(bs, 20, 600) : 0;
  }
  cfg.kidCount = n;
  Serial.printf("[kids] %d kids from NVS (HA-managed)\n", n);
}

void resetToConfig() {
  s_prefs.remove("list");
  loadConfig();
}

int add(const String& raw) {
  String name = cleanName(raw);
  if (!name.length() || cfg.kidCount >= MAX_KIDS) return -1;
  // id: first free kidN (Hebrew names can't make an ascii slug)
  String id;
  for (int n = 1; n < 100; n++) {
    id = String("kid") + n;
    if (indexOf(id) < 0) break;
  }
  // colour / avatar: first ones not used yet
  uint32_t color = kColors[0].rgb;
  for (int c = 0; c < kColorCount; c++) {
    bool used = false;
    for (int i = 0; i < cfg.kidCount; i++) used |= cfg.kids[i].color == kColors[c].rgb;
    if (!used) { color = kColors[c].rgb; break; }
  }
  const char* avatar = kAvatars[cfg.kidCount % (kAvatarCount - 1)].key;
  KidConfig& k = cfg.kids[cfg.kidCount++];
  k.id = id;
  k.name = name;
  k.color = color;
  k.avatar = avatar;
  k.brushSeconds = 0;
  save();
  return cfg.kidCount - 1;
}

bool remove(int idx) {
  if (idx < 0 || idx >= cfg.kidCount) return false;
  for (int i = idx; i < cfg.kidCount - 1; i++) cfg.kids[i] = cfg.kids[i + 1];
  cfg.kidCount--;
  cfg.kids[cfg.kidCount] = KidConfig();
  save();
  return true;
}

bool rename(int idx, const String& raw) {
  String name = cleanName(raw);
  if (idx < 0 || idx >= cfg.kidCount || !name.length() || name == cfg.kids[idx].name) return false;
  cfg.kids[idx].name = name;
  save();
  return true;
}

bool setAvatarHe(int idx, const String& he) {
  if (idx < 0 || idx >= cfg.kidCount) return false;
  for (int i = 0; i < kAvatarCount; i++)
    if (he == kAvatars[i].he || he == kAvatars[i].key) {
      cfg.kids[idx].avatar = kAvatars[i].key;
      save();
      return true;
    }
  return false;
}

bool setColorHe(int idx, const String& he) {
  if (idx < 0 || idx >= cfg.kidCount) return false;
  for (int i = 0; i < kColorCount; i++)
    if (he == kColors[i].he || he == kColors[i].key) {
      cfg.kids[idx].color = kColors[i].rgb;
      save();
      return true;
    }
  return false;
}

bool setBrushSeconds(int idx, int sec) {
  if (idx < 0 || idx >= cfg.kidCount || sec < 20 || sec > 600) return false;
  if (kidBrushSeconds(idx) == sec) return false;
  cfg.kids[idx].brushSeconds = sec;
  save();
  return true;
}

void setPhoto(int idx, bool hasPhoto) {
  if (idx < 0 || idx >= cfg.kidCount) return;
  if (hasPhoto) cfg.kids[idx].avatar = "photo";
  else if (cfg.kids[idx].avatar == "photo") cfg.kids[idx].avatar = "bear";
  save();
}
}  // namespace kids
