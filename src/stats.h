#pragma once
#include <Arduino.h>
#include "config.h"

// Wall clock: system time is seeded from the BM8563 RTC (stored as UTC) at
// boot and refreshed from NTP when Wi-Fi is up. Local time uses cfg.timezone.
namespace clock_ {
void begin();
bool valid();
bool localNow(struct tm& out);
void onNtpSynced();  // writes system time back to the RTC
void setEpoch(time_t utc);  // manual set (serial test tool) -> system time + RTC
}

// A "slot" is one brushing opportunity: slot = logicalDay*2 + (evening ? 1 : 0).
// Morning window [morning_start, morning_end), evening window [evening_start, evening_end).
// Between windows, `evening` names the slot that just closed (or, before the evening window,
// the morning one), and inWindow is false: a session then only earns the bonus star.
// Before morning_start belongs to the previous logical day.
struct SlotInfo {
  bool valid;
  int32_t day;   // days since 1970-01-01 (local logical day)
  bool evening;
  bool inWindow;
  int32_t slot() const { return day * 2 + (evening ? 1 : 0); }
};
SlotInfo currentSlot();

// Stars are capped and weekly: per logical day at most one for the morning, one for the evening
// and one bonus (any extra session). They reset every Sunday at morning_start; the finished
// week's count is kept as lastWeekStars for the HA weekly summary.
// Layout: the first fields match the old v1 record so it can be migrated in place.
struct KidStats {
  uint32_t magic = 0xB0057002;
  int32_t lastSlot = -100;   // last slot with a completed session
  uint16_t streak = 0;       // consecutive slots brushed without a miss
  uint16_t bestStreak = 0;
  uint32_t total = 0;        // all-time credited stars (not shown; v1 "stars")
  int32_t morningDay = -1;   // logical day of the last morning brush
  int32_t eveningDay = -1;
  uint32_t sessions = 0;     // all completed sessions, credited or not
  // ---- v2 ----
  int32_t bonusDay = -1;     // logical day the bonus star was used
  int32_t week = -1;         // week index weekStars belongs to
  uint16_t weekStars = 0;
  uint16_t lastWeekStars = 0;
};

enum Credit : uint8_t { CREDIT_NONE, CREDIT_SLOT, CREDIT_BONUS };

namespace stats {
void begin();
KidStats& get(int kid);
// Streak as it should be displayed now: 0 if a slot has been missed since.
uint16_t liveStreak(int kid);
bool brushedMorning(int kid);
bool brushedEvening(int kid);
// Records a completed session: what it earned, and whether the streak grew.
Credit recordCompleted(int kid, bool* streakGrew = nullptr);
uint16_t weekStars(int kid);      // this week (rolls over by itself)
uint16_t lastWeekStars(int kid);
void tick();                      // roll weeks over and save (call now and then)
void resetAll();
void forget(const String& id);  // delete a removed kid's stats from NVS
}
