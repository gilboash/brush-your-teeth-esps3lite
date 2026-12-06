#pragma once
#include <Arduino.h>

// Wi-Fi + MQTT (Home Assistant discovery) + OTA, running in its own FreeRTOS task on
// core 0. The UI only ever pushes to / pops from queues, so a dead broker or flaky
// Wi-Fi can never stall the timer. Events are buffered while offline.
//
// The net task never reads cfg.kids directly (the UI thread edits it when HA changes a
// kid). It works on a snapshot that the UI hands over with syncKids(). Kids are addressed
// by id everywhere, so a list change can't mix up messages that are already queued.
namespace net {

struct KidState {
  bool morning, evening;
  uint16_t streak;
  uint16_t stars;     // this week
  uint16_t lastWeek;  // stars of the previous week (weekly summary)
  bool operator!=(const KidState& o) const {
    return morning != o.morning || evening != o.evening || streak != o.streak || stars != o.stars ||
           lastWeek != o.lastWeek;
  }
};

// Device-level telemetry (battery etc.), retained on <base>/device.
struct DeviceState {
  int8_t battery;  // 0..100, -1 unknown
  bool charging;
  bool usbPower;   // external 5 V present (a full battery on USB reads "not charging")
};

enum CmdType : uint8_t {
  CMD_NONE,
  CMD_REMIND,       // id = kid or "" (everyone)
  CMD_ADD,          // arg = name
  CMD_REMOVE,       // id
  CMD_RENAME,       // id, arg = name
  CMD_AVATAR,       // id, arg = avatar label (he) or key
  CMD_COLOR,        // id, arg = colour label (he) or key
  CMD_PHOTO,        // id: take a profile photo with the camera
  CMD_AVATAR_FILE,  // id: /avatars/<id>.jpg was (re)written or deleted from the broker copy
  CMD_BRUSH_TIME,   // id, arg = total seconds (split into 4 zones)
};
struct Command {
  CmdType type;
  char id[16];
  char arg[64];
};

void begin();
bool configured();
void syncKids();  // UI thread, after any cfg.kids change (and once at boot)
void publishState(const String& id, const KidState& st);
// credit: 0 none (daily cap reached), 1 morning/evening star, 2 bonus star; ignored when aborted
void publishSession(const String& id, uint32_t durationSec, bool completed, uint8_t credit = 0);
void publishDevice(const DeviceState& d);
// Camera snapshot now (in the net task, off the UI core) -> retained <base>/<id>/snapshot.
void requestSnapshot(const String& id);
// Profile photo -> retained <base>/<id>/avatar (the broker keeps it across reflashes).
// Takes ownership of jpg (malloc'd).
void publishAvatar(const String& id, uint8_t* jpg, size_t len);
bool pollCommand(Command& out);
void injectCommand(const Command& c);  // test hook: as if it came from MQTT
bool takeNtpSynced();                  // true once after the first NTP sync
void setLowPower(bool on);             // battery saver: modem sleep while on battery

int otaProgress();  // -1 = idle, 0..100 = updating
bool wifiUp();
bool mqttUp();
String ip();
// Home network only: private IPv4, IPv6 link-local (fe80::/10), ULA (fc00::/7), or our own public
// IPv6 /64. The device also gets a public IPv6 address; this keeps the web page and console closed
// to the internet even if the router lets inbound IPv6 through.
bool isLocalClient(const IPAddress& a);
}  // namespace net
