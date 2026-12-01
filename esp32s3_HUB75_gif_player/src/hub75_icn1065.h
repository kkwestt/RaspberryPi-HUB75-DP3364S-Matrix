// ESP32-S3 output driver for ICN1065 (ICND1065L) + DP32020 HUB75 panels,
// 160x80, 1/40 scan.
//
// Same LCD_CAM + GDMA path as hub75_dp3364s.h; the bitstream comes from
// icn1065.h. The DMA ring is [train 0][data][train 1][data]... and every train
// writes one config register, so one turn of the ring writes all of them.
// show() re-encodes the pixel bits of the shared data buffer in place.
#pragma once

#include <stdint.h>

#include "hub75_dp3364s.h"  // Hub75Pins
#include "icn1065.h"

class Icn1065Display {
 public:
  static constexpr int kWidth = icn1065::kWidth;
  static constexpr int kHeight = icn1065::kHeight;

  // panels and frames_per_init are accepted for interface compatibility: the
  // module is always 160x80 and every frame writes one register.
  bool begin(const Hub75Pins &pins, int panels, uint32_t pclk_hz, int frames_per_init);

  int width() const { return kWidth; }
  int height() const { return kHeight; }

  // Encode an RGB565 image (160 x 80, row-major) into the frame.
  void show(const uint16_t *rgb565);

  // 0..100, applied through the gray table on the next show().
  void setBrightness(int percent);

  // Not wired: the LED current sits in the ICND1065 register table (ICN_REGS).
  void setCurrentGain(uint8_t value) { (void)value; }
  void setCurrentBoost(bool on) { (void)on; }

  // New line period (HUB75 clocks per scan line), gray depth (12 or 13 bits)
  // and CLK while running. The panel gets brighter as the period shortens,
  // down to where the driver IC stops finishing a line. false, and nothing
  // changes, when the combination does not fit. The picture on show keeps its
  // pixel data; show() again takes it through the new gray table.
  bool applyTiming(int row_clks, int gray_bits, uint32_t pclk_hz);

  void stop();
  // Restarts the output if it stopped; false if a restart was needed. The
  // registers at that moment are then in lastStopInfo().
  bool ensureRunning();
  uint32_t restarts() const { return restarts_; }
  static const char *lastStopInfo() { return last_stop_info_; }

  uint32_t frameRate() const;

  const char *error() const { return error_; }
  static const char *debugState();

 private:
  void writeBackCache(void *p, size_t bytes);
  void flushFrame();
  void rebuildLut();
  bool buildRing();
  void startOutput();
  void refreshPixels(const uint16_t *rgb565);
#if ICN_DIAG_CYCLE
  void applyVariant(int index);
  void stampDots();
#endif

  uint32_t restarts_ = 0;
  bool stopped_ = false;
  icn1065::Timing timing_;
  icn1065::Layout layout_ = {};
  uint16_t lut_[256];
  int brightness_ = 100;
  int gray_bits_ = 12;
  const icn1065::Reg *regs_ = nullptr;
  int reg_count_ = 0;
  uint16_t *train_buf_ = nullptr;  // PSRAM: reg_count_ trains back to back
  uint16_t *frame_buf_ = nullptr;  // PSRAM: the data phase
  void *desc_ = nullptr;
  size_t desc_count_ = 0;
  uint32_t pclk_hz_ = 0;
  const char *error_ = "";
  static char last_stop_info_[160];  // LCD_CAM and GDMA registers when the output last stopped

  // Diagnostic ICN_DIAG_CYCLE: the last picture, to re-encode it for the next
  // variant, and the variant on show and when it was applied.
  uint16_t *last_frame_ = nullptr;
  int diag_index_ = 0;
  int64_t diag_since_us_ = 0;
};
