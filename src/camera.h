#pragma once
#include <Arduino.h>

// GC0308 camera on the CoreS3: one JPEG snapshot per brushing session for the
// Home Assistant dashboard. The sensor is configured once at boot over SCCB
// (which shares the internal I2C pins); afterwards only the DVP data pins are
// used, and the internal I2C bus is handed back to M5Unified.
namespace cam {
bool begin();
bool present();
// Grabs a fresh frame and encodes it. On success *out is malloc'd; caller frees.
bool captureJpeg(uint8_t** out, size_t* len);
// Motion detection (background task, ~2.5 frames/s on a 16x12 luminance grid).
bool takeMotion();             // true once per detected movement
void suppressMotion(uint32_t ms);  // ignore motion briefly, e.g. after the screen's own light changes
uint16_t motionScore();        // last score, for tuning
void setMotionInterval(uint32_t ms);  // 400 ms on USB, slower on battery
void pauseMotion(bool paused);
// Copy a fresh 320x240 frame into an RGB565 (big-endian, like M5Canvas) buffer. For the
// live preview while taking a profile photo.
bool previewInto(uint8_t* dst, size_t dstLen);
// Profile photo: centre crop (the circle shown on the preview), scaled to size x size, JPEG.
bool avatarJpeg(uint8_t** out, size_t* len, int size = 128);        // battery + screen off: wake only by touch/proximity/light
}
