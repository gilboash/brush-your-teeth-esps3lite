#include "stats.h"
#include <M5Unified.h>
#include <Preferences.h>
#include <sys/time.h>

// days since 1970-01-01 for a civil date (Howard Hinnant's algorithm)
static int32_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int32_t)doe - 719468;
}

namespace clock_ {
static constexpr int kMinValidYear = 2025;

void begin() {
  setenv("TZ", cfg.timezone.c_str(), 1);
  tzset();
  if (!M5.Rtc.isEnabled()) return;
  m5::rtc_datetime_t dt;
  if (!M5.Rtc.getDateTime(&dt) || dt.date.year < kMinValidYear) {
    Serial.println("[clock] RTC not set; waiting for NTP");
    return;
  }
  // RTC holds UTC.
  time_t t = (time_t)daysFromCivil(dt.date.year, dt.date.month, dt.date.date) * 86400 +
             dt.time.hours * 3600 + dt.time.minutes * 60 + dt.time.seconds;
  timeval tv{t, 0};
  settimeofday(&tv, nullptr);
  Serial.printf("[clock] from RTC: %04d-%02d-%02d %02d:%02d UTC\n", dt.date.year, dt.date.month,
                dt.date.date, dt.time.hours, dt.time.minutes);
}

bool valid() {
  time_t now = time(nullptr);
  struct tm g;
  gmtime_r(&now, &g);
  return g.tm_year + 1900 >= kMinValidYear;
}

bool localNow(struct tm& out) {
  time_t now = time(nullptr);
  localtime_r(&now, &out);
  return out.tm_year + 1900 >= kMinValidYear;
}

void setEpoch(time_t utc) {
  timeval tv{utc, 0};
  settimeofday(&tv, nullptr);
  onNtpSynced();
}

void onNtpSynced() {
  if (!M5.Rtc.isEnabled() || !valid()) return;
  time_t now = time(nullptr);
  struct tm g;
  gmtime_r(&now, &g);
  M5.Rtc.setDateTime(&g);
  Serial.println("[clock] RTC updated from NTP");
}
}  // namespace clock_

SlotInfo currentSlot() {
  SlotInfo s{false, 0, false, false};
  struct tm lt;
  if (!clock_::localNow(lt)) return s;
  int32_t day = daysFromCivil(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
  int minutes = lt.tm_hour * 60 + lt.tm_min;
  s.valid = true;
  bool wraps = cfg.eveningEndMin < cfg.eveningStartMin;  // evening window ends after midnight
  if (minutes < cfg.morningStartMin) {
    s.day = day - 1;
    s.evening = true;
    s.inWindow = wraps && minutes < cfg.eveningEndMin;
  } else {
    s.day = day;
    s.evening = minutes >= cfg.eveningStartMin;
    s.inWindow = s.evening ? (wraps || minutes < cfg.eveningEndMin)
                           : minutes < cfg.morningEndMin;
  }
  return s;
}

namespace stats {
static KidStats s_stats[MAX_KIDS];
static Preferences s_prefs;

static String key(int kid) {
  String k = "k_" + cfg.kids[kid].id;
  return k.substring(0, 15);  // NVS key limit
}

static void save(int kid) {
  s_prefs.putBytes(key(kid).c_str(), &s_stats[kid], sizeof(KidStats));
}

static constexpr uint32_t kMagicV1 = 0xB0057001;
static constexpr size_t kSizeV1 = offsetof(KidStats, bonusDay);  // magic..sessions = 28 bytes
static_assert(offsetof(KidStats, bonusDay) == 28, "v1 layout changed");

// Weeks start on Sunday (day 0 = Thursday 1970-01-01).
static int32_t weekOf(int32_t day) { return (day + 4) / 7; }

static void roll(int kid) {
  KidStats& s = s_stats[kid];
  SlotInfo cur = currentSlot();
  if (!cur.valid) return;
  int32_t w = weekOf(cur.day);
  if (s.week == w) return;
  s.lastWeekStars = (s.week == w - 1) ? s.weekStars : 0;
  s.weekStars = 0;
  s.week = w;
  save(kid);
}

void begin() {
  static bool opened = false;  // begin() is also called to reload after the kid list changes
  if (!opened) opened = s_prefs.begin("stats", false);
  for (int i = 0; i < cfg.kidCount; i++) {
    KidStats tmp;
    size_t n = s_prefs.getBytesLength(key(i).c_str());
    s_stats[i] = KidStats();
    if (n == sizeof tmp && s_prefs.getBytes(key(i).c_str(), &tmp, sizeof tmp) == sizeof tmp &&
        tmp.magic == KidStats().magic) {
      s_stats[i] = tmp;
    } else if (n == kSizeV1 && s_prefs.getBytes(key(i).c_str(), &tmp, kSizeV1) == kSizeV1 && tmp.magic == kMagicV1) {
      memcpy(&s_stats[i], &tmp, kSizeV1);  // keep streak / today's slots; weekly stars start at 0
      s_stats[i].magic = KidStats().magic;
      save(i);
      Serial.printf("[stats] %s migrated to v2\n", cfg.kids[i].id.c_str());
    }
    roll(i);
  }
}

void tick() {
  for (int i = 0; i < cfg.kidCount; i++) roll(i);
}

uint16_t weekStars(int kid) {
  roll(kid);
  return s_stats[kid].weekStars;
}

uint16_t lastWeekStars(int kid) {
  roll(kid);
  return s_stats[kid].lastWeekStars;
}

KidStats& get(int kid) { return s_stats[kid]; }

uint16_t liveStreak(int kid) {
  const KidStats& s = s_stats[kid];
  SlotInfo cur = currentSlot();
  if (!cur.valid) return s.streak;
  // Inside a window: alive if the last brush was this slot or the one before.
  // Between windows the current slot has closed, so it must have been brushed.
  return (cur.slot() - s.lastSlot <= (cur.inWindow ? 1 : 0)) ? s.streak : 0;
}

bool brushedMorning(int kid) {
  SlotInfo cur = currentSlot();
  return cur.valid && s_stats[kid].morningDay == cur.day;
}

bool brushedEvening(int kid) {
  SlotInfo cur = currentSlot();
  return cur.valid && s_stats[kid].eveningDay == cur.day;
}

Credit recordCompleted(int kid, bool* streakGrew) {
  roll(kid);
  KidStats& s = s_stats[kid];
  bool grew = false;
  Credit credit = CREDIT_SLOT;  // no clock yet: can't tell slots apart, just count it
  s.sessions++;
  SlotInfo cur = currentSlot();
  if (cur.valid) {
    int32_t& slotDay = cur.evening ? s.eveningDay : s.morningDay;
    if (cur.inWindow && slotDay != cur.day) {
      slotDay = cur.day;
      int32_t slot = cur.slot();
      if (slot != s.lastSlot) {
        s.streak = (slot - s.lastSlot == 1) ? s.streak + 1 : 1;
        s.lastSlot = slot;
        grew = true;
      }
      if (s.streak > s.bestStreak) s.bestStreak = s.streak;
    } else if (s.bonusDay != cur.day) {
      s.bonusDay = cur.day;
      credit = CREDIT_BONUS;
    } else {
      credit = CREDIT_NONE;
    }
  }
  if (credit != CREDIT_NONE) {
    s.weekStars++;
    s.total++;
  }
  save(kid);
  if (streakGrew) *streakGrew = grew;
  return credit;
}

void forget(const String& id) { s_prefs.remove(("k_" + id).substring(0, 15).c_str()); }

void resetAll() {
  for (int i = 0; i < cfg.kidCount; i++) {
    s_stats[i] = KidStats();
    save(i);
  }
}
}  // namespace stats
