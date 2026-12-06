#pragma once
#include <Arduino.h>

// All drawing goes to one 320x240 PSRAM canvas, pushed to the LCD once per frame.
namespace ui {

struct IdleView {
  bool dimmed;
  int remindKid;  // -1 none, -2 everyone, else kid index
};

struct BrushView {
  int kid;
  uint32_t elapsedMs, totalMs;
  int zone;          // 0..3 (TL, TR, BL, BR)
  int popped;        // monsters popped so far, 0..16
  uint32_t popAt[16];  // millis() when each monster popped
  bool paused;
};

struct DoneView {
  int kid;
  uint32_t sinceMs;  // time since entering the done screen
  uint16_t streak;
  uint32_t stars;     // this week
  bool streakGrew;
  uint8_t credit;     // Credit: 0 none (daily cap), 1 slot star, 2 bonus star
};

struct SettingsView {
  uint8_t volume;
};

enum SettingsButton { BTN_NONE, BTN_VOL_DOWN, BTN_VOL_UP, BTN_TEST, BTN_EXIT };

void begin();
void drawIdle(const IdleView& v);
void drawSelect(uint32_t sinceMs);
void drawPrepare(int kid, uint32_t remainMs, uint32_t totalMs);
void drawBrushing(const BrushView& v);
void drawDone(const DoneView& v);
void drawSettings(const SettingsView& v);
void drawOta(int percent);
void present();
void dumpScreen(Print& out);  // raw RGB565 frame over serial (test tool)

int selectHit(int x, int y);  // kid index or -1
bool cancelHit(int x, int y);  // the X in the top-right corner (prepare / brushing)
SettingsButton settingsHit(int x, int y);
void startConfetti();
void reloadKids();          // after the kid list changed (avatars, photos)
void reloadAvatar(int kid);
void drawPhoto(int kid, uint32_t remainMs, bool flash);  // live preview while taking a profile photo
}  // namespace ui
