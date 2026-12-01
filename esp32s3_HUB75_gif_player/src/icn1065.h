// ICND1065L (ICN1065) + DP32020 HUB75 bitstream generator, no ESP32 here.
//
// Panel: 160x80, 1/40 scan. Two serial chains of 10 ICND1065 chips, R1G1B1 for
// rows 0..39 and R2G2B2 for rows 40..79. The rows are not addressed on A-E:
// DP32020 serial decoder shift registers pick them, clocked through the HUB75
// A (DCK), B (RCK) and C (DIN) lines.
//
// Every array element is the state of the parallel bus during one CLK period,
// bit positions as in dp3364s.h. One frame:
//
//   train : quiet, LAT 3 (VSYNC), LAT 11 (PRE_ACT1), LAT 14 (PRE_ACT2), then
//           the words 00AA, 01AA, one config register, 0055, 0155. Each word is
//           16 bits for every chip, MSB first, with LAT high over its last 5
//           clocks. One register per frame; the caller cycles through a ring of
//           trains to write them all.
//   data  : 40 lines x 16 channels x 160 clocks, LAT high on the last clock of
//           every 160-clock pass. Underneath runs the scan: a row period is
//           row_clks clocks and carries a 4-clock OE pulse (the ICND1065 ROW
//           input) inside the DCK blanking of one DP32020 shift pulse. The
//           first period of a frame has a 12-clock OE pulse and shifts the '1'
//           in for row 0. The data phase is padded to whole 40-row scan
//           cycles, so each frame starts on a row-0 boundary and the decoder
//           stays in step.
//
// Layout and command widths follow board707/DMD_STM32 (DMD_RGB_ICN1065), with
// the shift-register row select as captured by kingdo9 from receiver cards.
#pragma once

#include <stddef.h>
#include <stdint.h>

// Register table: 313 = "P2 ICND1065L DP32020 1/40" (default), 18 = the same
// panel with a DP32020B decoder, 0 = the DMD_STM32 table (one word on every
// lane).
#ifndef ICN_REGS
#define ICN_REGS 313
#endif

namespace icn1065 {

constexpr int kWidth = 160;
constexpr int kHeight = 80;
constexpr int kChips = kWidth / 16;        // ICND1065 per chain, 16 outputs each
constexpr int kScan = kHeight / 2;         // scan lines; two of them lit at once
constexpr int kBits = 16;                  // shift register width: one gray word
constexpr int kPassClks = kChips * kBits;  // one channel of every chip: 160 clocks
constexpr int kPasses = kScan * kBits;     // data latches per frame: 640
constexpr int kAlign = 32;                 // words per PSRAM DMA block (64 bytes)
constexpr int kMinRowClks = 32;            // smallest row period the layout takes

// The driver IC changes its line somewhere inside its OE pulse and lights that
// line from there on. The DP32020 blanks its outputs while DCK is high and
// switches rows at the DCK rising edge. So the row that is lit and the line
// the driver shows can only disagree while OE is high and DCK is low, and
// with a row period as short as the driver's lit time that shows as a ghost
// of the neighbouring row.
enum class Order {
  OeInDck,   // OE inside the DCK blanking: the row is dark while the line changes
  OeThenRow, // OE first, then the decoder, as captured from receiver cards
  RowThenOe, // the decoder settles first, then OE (DMD_STM32)
};

// The driver IC lights a line for a fixed time after its row pulse and then
// goes dark until the next one, so the row period sets how bright the panel
// is: 160 clocks leave it dark for more than half of every line.
struct Timing {
  int row_clks = 64;       // clocks per scan line
  int oe_clks = 4;         // OE pulse that switches the driver to the next line
  int first_oe_clks = 12;   // OE pulse that starts the frame
  int oe_after_row = 38;    // RowThenOe: row-select pulse start to OE pulse start
  int a_clks = 5;           // DCK high time, at least 500 ns (DP32020 Tshadow)
  int b_lead = 2;           // RCK and DIN go high this many clocks before DCK
  Order order = Order::OeInDck;
  bool rck_pulse = true;    // RCK high around DCK, as the receiver cards do
  int quiet_clks = 768;     // idle clocks before the train: no OE, no row select
};

// Config registers, address << 8 | value, with a value per colour lane: the
// red, green and blue chips sit on their own chains.
struct Reg {
  uint16_t r, g, b;
};

// DCK high clocks that keep the DP32020 blanking time at 500 ns or more.
int a_clks_for(uint32_t pclk_hz);

// Register table chosen by ICN_REGS and its length.
const Reg *registers(int *count);

struct Layout {
  int train_words;  // one train, padded for PSRAM DMA
  int data_words;   // the data phase, padded for PSRAM DMA
  int periods;      // row periods in the data phase, a multiple of kScan
};

// false if the timing does not fit (pulses overlap or run past the row period).
bool layout(const Timing &t, Layout *out);
size_t max_data_words();  // data_words of the longest layout, for allocation

// 8-bit colour -> gray word of `bits` bits (CIE 1931 lightness).
void build_lut(uint16_t lut[256], int brightness_percent, int bits);

// One train: commands plus the register session for `reg`.
void build_train(uint16_t *out, const Timing &t, const Reg &reg);

// Scan pattern of the data phase: OE and DP32020 pulses. Pixel bits are left
// alone when keep_data is set, cleared otherwise.
void build_scan(uint16_t *out, const Timing &t, bool keep_data);

// Gray data of an RGB565 frame (kWidth x kHeight, row-major) into the data
// phase built by build_scan(). row_offset moves the picture by that many scan
// lines, for a driver whose row pointer runs ahead of the decoder.
void encode(uint16_t *data, const Timing &t, const uint16_t *rgb565, const uint16_t lut[256],
            bool mirror_x, int row_offset);

}  // namespace icn1065
