// QMI8658 accelerometer / gyroscope on the board's I2C bus.
//
// Only the accelerometer is used, and only to tell which way up the panel is
// hanging. A 384x64 strip has exactly two sensible orientations - as built and
// turned over - so this answers one question: is the picture upside down?
#pragma once

#include <Arduino.h>

class Imu {
 public:
  // Probes both I2C addresses and checks WHO_AM_I. Wire must already be started
  // (the RTC does that first).
  bool begin();
  bool ok() const { return ok_; }
  uint8_t address() const { return addr_; }
  uint8_t who_am_i() const { return who_; }

  // Acceleration in g. False when the chip is missing or the read failed.
  bool read(float *x, float *y, float *z);

 private:
  bool ok_ = false;
  uint8_t addr_ = 0;
  uint8_t who_ = 0;
};
