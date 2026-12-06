#pragma once
#include <Arduino.h>
#include "config.h"

// Kid profiles, editable from Home Assistant (add / remove / rename / avatar / colour / photo).
//
// Persistence: once a kid is edited from HA, the list lives in NVS ("kids" namespace), which
// survives OTA and `uploadfs`. data/config.json `kids` is only the initial seed (or what
// `kidsreset` on the console goes back to).
namespace kids {

struct Choice { const char* key; const char* he; uint32_t rgb; };
extern const Choice kAvatars[];   // bear, bunny, cat, frog, owl, photo
extern const int kAvatarCount;
extern const Choice kColors[];
extern const int kColorCount;

void begin();      // load NVS override if present (call after loadConfig)
void save();       // write cfg.kids to NVS
void resetToConfig();

int add(const String& name);  // returns new index, or -1 if full / bad name
bool remove(int idx);
bool rename(int idx, const String& name);
bool setAvatarHe(int idx, const String& he);  // HA select label -> key
bool setColorHe(int idx, const String& he);
void setPhoto(int idx, bool hasPhoto);
bool setBrushSeconds(int idx, int sec);  // 20..600; false if unchanged / out of range

int indexOf(const String& id);
const char* avatarHe(const String& key);
const char* colorHe(uint32_t rgb);  // nearest palette name
String cleanName(const String& raw);
}  // namespace kids
