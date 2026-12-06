#include "proximity.h"
#include "config.h"
#include <M5Unified.h>

namespace proximity {

static constexpr uint8_t ADDR = 0x23;
static constexpr uint32_t FREQ = 400000;
static constexpr uint8_t REG_ALS_CONTR = 0x80;
static constexpr uint8_t REG_PS_CONTR = 0x81;
static constexpr uint8_t REG_PS_LED = 0x82;
static constexpr uint8_t REG_PS_N_PULSES = 0x83;
static constexpr uint8_t REG_PS_MEAS_RATE = 0x84;
static constexpr uint8_t REG_PART_ID = 0x86;
static constexpr uint8_t REG_PS_DATA_0 = 0x8D;

static bool s_present = false;
static uint16_t s_raw = 0;
static float s_base = -1;
static uint32_t s_lastPoll = 0;
static uint32_t s_lastWave = 0;
static bool s_armed = true;
static uint32_t s_nearSince = 0;
static constexpr uint8_t REG_ALS_DATA = 0x88;  // CH1 lo/hi, CH0 lo/hi
static uint16_t s_als = 0;
static float s_alsBase = -1;
static bool s_lightsOn = false;
static uint32_t s_lastLights = 0;

bool begin() {
  uint8_t id = M5.In_I2C.readRegister8(ADDR, REG_PART_ID, FREQ);
  s_present = (id >> 4) == 0x9;  // PART_ID 0x92
  if (!s_present) {
    Serial.printf("[prox] LTR-553 not found (id=0x%02X)\n", id);
    return false;
  }
  M5.In_I2C.writeRegister8(ADDR, REG_PS_LED, 0x7F, FREQ);        // 60 kHz, 100% duty, 100 mA
  M5.In_I2C.writeRegister8(ADDR, REG_PS_N_PULSES, 0x08, FREQ);   // 8 LED pulses
  M5.In_I2C.writeRegister8(ADDR, REG_PS_MEAS_RATE, 0x00, FREQ);  // 50 ms
  M5.In_I2C.writeRegister8(ADDR, REG_PS_CONTR, 0x03, FREQ);      // PS active
  M5.In_I2C.writeRegister8(ADDR, REG_ALS_CONTR, 0x0D, FREQ);     // ALS active, gain 8x (1-8k lux)
  Serial.println("[prox] LTR-553 ready");
  return true;
}

bool update() {
  if (!s_present) return false;
  uint32_t now = millis();
  if (now - s_lastPoll < 50) return false;
  s_lastPoll = now;

  uint8_t a[4];
  if (M5.In_I2C.readRegister(ADDR, REG_ALS_DATA, a, 4, FREQ)) {
    s_als = a[2] | (a[3] << 8);  // CH0 (visible + IR)
    if (s_alsBase < 0) s_alsBase = s_als;
    // A light switched on: well above the slow baseline (and not just noise in the dark).
    if (s_als > 40 && s_als > s_alsBase * 2.0f + 20 && now - s_lastLights > 5000) {
      s_lightsOn = true;
      s_lastLights = now;
      Serial.printf("[prox] lights on: als=%u base=%.0f\n", s_als, s_alsBase);
    }
    s_alsBase += (s_als - s_alsBase) * 0.01f;  // ~5 s time constant at 20 Hz
  }

  uint8_t b[2];
  if (!M5.In_I2C.readRegister(ADDR, REG_PS_DATA_0, b, 2, FREQ)) return false;
  s_raw = ((b[1] & 0x07) << 8) | b[0];
  if (s_base < 0) s_base = s_raw;

  int delta = (int)s_raw - (int)s_base;
  bool wave = false;
  if (s_armed && delta > cfg.proxThreshold && now - s_lastWave > 1500) {
    wave = true;
    s_armed = false;
    s_lastWave = now;
    Serial.printf("[prox] wave raw=%u base=%.0f\n", s_raw, s_base);
  }
  if (!s_armed && delta < cfg.proxThreshold / 2) s_armed = true;

  // Track the baseline slowly, and only when nothing is near, so a
  // hand held in front doesn't get absorbed into it.
  if (delta < cfg.proxThreshold / 2) {
    s_base += (s_raw - s_base) * 0.02f;
    s_nearSince = 0;
  } else if (!s_nearSince) {
    s_nearSince = now;
  } else if (now - s_nearSince > 10000) {
    // Something has sat in front for 10 s (or ambient IR shifted): adopt it as
    // the new baseline so the sensor doesn't stay stuck "near" forever.
    s_base = s_raw;
    s_armed = true;
    s_nearSince = 0;
  }
  return wave;
}

bool takeLightsOn() {
  bool v = s_lightsOn;
  s_lightsOn = false;
  return v;
}
uint16_t ambient() { return s_als; }
bool present() { return s_present; }
uint16_t raw() { return s_raw; }
uint16_t baseline() { return s_base < 0 ? 0 : (uint16_t)s_base; }
}  // namespace proximity
