#pragma once
#include <Arduino.h>

// LTR-553ALS-WA proximity sensor on the CoreS3 internal I2C bus (0x23).
// Detects a "hand wave": a rise of the PS reading well above an adaptive baseline.
namespace proximity {
bool begin();
// Call every loop; polls the sensor at ~20 Hz. Returns true once per wave.
bool update();
// True once when the ambient light jumps (e.g. the bathroom light is switched on).
bool takeLightsOn();
uint16_t ambient();
bool present();
uint16_t raw();
uint16_t baseline();
}
