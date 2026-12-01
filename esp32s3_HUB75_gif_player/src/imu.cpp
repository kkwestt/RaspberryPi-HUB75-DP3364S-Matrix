#include "imu.h"

#include <Wire.h>

namespace {
constexpr uint8_t REG_WHO_AM_I = 0x00;
constexpr uint8_t REG_CTRL1 = 0x02;   // bit 6 = address auto-increment
constexpr uint8_t REG_CTRL2 = 0x03;   // accelerometer: self-test, range, rate
constexpr uint8_t REG_CTRL7 = 0x08;   // enable bits
constexpr uint8_t REG_AX_L = 0x35;    // AX_L..AZ_H, six bytes
constexpr uint8_t WHO_QMI8658 = 0x05;

bool write_reg(uint8_t addr, uint8_t reg, uint8_t val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool read_regs(uint8_t addr, uint8_t reg, uint8_t *buf, size_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(static_cast<int>(addr), static_cast<int>(n)) != static_cast<int>(n)) return false;
  for (size_t i = 0; i < n; ++i) buf[i] = Wire.read();
  return true;
}
}  // namespace

bool Imu::begin() {
  ok_ = false;
  for (uint8_t a : {0x6B, 0x6A}) {
    uint8_t who = 0;
    if (!read_regs(a, REG_WHO_AM_I, &who, 1)) continue;
    who_ = who;
    if (who != WHO_QMI8658) continue;
    addr_ = a;
    // Address auto-increment, or a six-byte burst read hands back the same
    // register six times and all three axes come out identical.
    uint8_t ctrl1 = 0;
    read_regs(a, REG_CTRL1, &ctrl1, 1);
    if (!write_reg(a, REG_CTRL1, static_cast<uint8_t>(ctrl1 | 0x40))) return false;
    // accelerometer at +-4 g, 125 Hz; that is plenty for "which way is down"
    if (!write_reg(a, REG_CTRL2, 0x15)) return false;
    if (!write_reg(a, REG_CTRL7, 0x01)) return false;  // aEN
    delay(20);
    ok_ = true;
    return true;
  }
  return false;
}

bool Imu::read(float *x, float *y, float *z) {
  if (!ok_) return false;
  uint8_t b[6];
  if (!read_regs(addr_, REG_AX_L, b, sizeof(b))) return false;
  const int16_t rx = static_cast<int16_t>(b[0] | (b[1] << 8));
  const int16_t ry = static_cast<int16_t>(b[2] | (b[3] << 8));
  const int16_t rz = static_cast<int16_t>(b[4] | (b[5] << 8));
  const float scale = 4.0f / 32768.0f;  // matches the +-4 g range set above
  *x = rx * scale;
  *y = ry * scale;
  *z = rz * scale;
  return true;
}
