#include "icn1065.h"

#include <math.h>
#include <string.h>

#include <algorithm>

#include "dp3364s.h"  // bus bit positions

namespace icn1065 {
namespace {

using dp3364s::BIT_A;
using dp3364s::BIT_B;
using dp3364s::BIT_C;
using dp3364s::BIT_LAT;
using dp3364s::BIT_ROW;  // HUB75 OE pin, the ICND1065 ROW input

constexpr uint16_t kDataMask = dp3364s::DATA_MASK;

// Command widths, counted in CLK cycles with LAT high.
constexpr int kVSync = 3;      // resets the driver's line counters
constexpr int kPreAct1 = 11;   // unlocks register writes
constexpr int kPreAct2 = 14;
constexpr int kRegLatch = 5;   // takes the word just shifted as a register
constexpr int kCmdPad = 8;     // LAT-low clocks between commands
constexpr uint16_t kWrap0 = 0x00aa, kWrap1 = 0x01aa, kWrap2 = 0x0055, kWrap3 = 0x0155;
constexpr int kTrainBody = 1 + kVSync + kCmdPad + kPreAct1 + kCmdPad + kPreAct2 + kCmdPad +
                           5 * kPassClks + kCmdPad;

constexpr Reg all(uint16_t v) { return {v, v, v}; }

// Receiver-card profiles for this module, from the ICND1065L catalog of
// kingdo9/rpi-rgb-led-matrix_pwm_experiment (lib/spwm/registertest/data).
// Register 2 is 0x40 | (scan lines - 1); the per-lane words carry the gain and
// low-gray settings of the LED bins.
[[maybe_unused]] constexpr Reg kRegsDp32020[] = {
    all(0x0000), all(0x0267), all(0x0340), all(0x041a), all(0x0500), all(0x0601), all(0x0720),
    {0x0c18, 0x0c1e, 0x0c1e}, all(0x0d01), all(0x0e88), all(0x0f01), all(0x1040), all(0x1127),
    all(0x1800), {0x1906, 0x1908, 0x190a}, {0x1c61, 0x1c72, 0x1c6c}, all(0x1dea),
    {0x1e71, 0x1e75, 0x1eb5}, {0x2040, 0x2060, 0x2060}, all(0x2100), all(0x2340), all(0x74a0)};

[[maybe_unused]] constexpr Reg kRegsDp32020B[] = {
    all(0x0000), all(0x0267), all(0x0360), all(0x043c), all(0x0500), all(0x0601), all(0x0720),
    {0x0c18, 0x0c0f, 0x0c1e}, all(0x0d01), all(0x0e88), all(0x0f01), all(0x1040), all(0x1127),
    all(0x1800), {0x1906, 0x1908, 0x190a}, all(0x1c7f), all(0x1dea), {0x1e71, 0x1e45, 0x1e65},
    {0x2040, 0x2060, 0x2060}, all(0x2100), all(0x2340), all(0x74a0)};

// DMD_RGB_ICN1065: one register per frame, the same word on every lane.
[[maybe_unused]] constexpr Reg kRegsDmd[] = {
    all(0x00aa), all(0x01aa), all(0x0200 | (kScan - 1)), all(0x0335), all(0x0412), all(0x0500),
    all(0x0601), all(0x0720), all(0x0c18), all(0x0d01), all(0x0e86), all(0x0f01), all(0x1040),
    all(0x1127), all(0x1200), all(0x1300), all(0x1400), all(0x1500), all(0x1600), all(0x1800),
    all(0x1906), all(0x1c60), all(0x1dca), all(0x1e73), all(0x1f00), all(0x2000), all(0x2100),
    all(0x2200), all(0x2300), all(0x2400), all(0x2500), all(0x2600), all(0x2700), all(0x7000),
    all(0x7100), all(0x7200), all(0x7300), all(0x74a0)};

// Where the row-select pulse and the OE pulse sit in one row period.
struct Period {
  int pulse;    // first clock of the DP32020 pulse
  int oe;       // first clock of the OE pulse
  int oe_clks;  // its width
};

int pulse_clks(const Timing &t) { return t.b_lead + t.a_clks; }

Period period(const Timing &t, bool first) {
  Period p;
  p.oe_clks = first ? t.first_oe_clks : t.oe_clks;
  switch (t.order) {
    case Order::OeInDck:
      // The OE pulse starts with DCK, inside the decoder's blanking. Whether
      // the driver changes its line at the rising or the falling edge of OE,
      // the row is dark for the whole of that change.
      p.pulse = 0;
      p.oe = t.b_lead;
      break;
    case Order::OeThenRow:
      // about 40 % into the period, where the receiver cards put it
      p.oe = t.row_clks * 20 / 52;
      p.pulse = p.oe + p.oe_clks + 2;
      break;
    case Order::RowThenOe:
      // The decoder switches first and gets oe_after_row clocks to settle
      // before the driver follows with its line.
      p.pulse = 0;
      p.oe = std::min(t.oe_after_row, t.row_clks / 2);
      if (first || p.oe < pulse_clks(t) + 2) p.oe = pulse_clks(t) + 2;
      break;
  }
  return p;
}

size_t align_words(size_t words) { return (words + kAlign - 1) / kAlign * kAlign; }

// Data clocks before the alignment padding: whole scan cycles, so that the
// next frame starts on a row-0 boundary.
size_t raw_data_words(int row_clks) {
  const size_t cycle = static_cast<size_t>(kScan) * row_clks;
  return (static_cast<size_t>(kPasses) * kPassClks + cycle - 1) / cycle * cycle;
}

// One register word for every chip, 16 bits each, MSB first. LAT goes high
// over the last 5 clocks of the word, those of the last chip in the chain:
// the register latch overlaps the tail of the data. The value can differ per
// colour lane, since the lanes are separate chains.
void reg_word(uint16_t *&p, uint16_t r, uint16_t g, uint16_t b) {
  constexpr uint16_t kR = dp3364s::BIT_R1 | dp3364s::BIT_R2;
  constexpr uint16_t kG = dp3364s::BIT_G1 | dp3364s::BIT_G2;
  constexpr uint16_t kB = dp3364s::BIT_B1 | dp3364s::BIT_B2;
  for (int c = 0; c < kChips; ++c)
    for (int j = kBits - 1; j >= 0; --j) {
      uint16_t v = 0;
      if ((r >> j) & 1) v |= kR;
      if ((g >> j) & 1) v |= kG;
      if ((b >> j) & 1) v |= kB;
      *p++ = static_cast<uint16_t>(v | ((c == kChips - 1 && j < kRegLatch) ? BIT_LAT : 0));
    }
}

void reg_word(uint16_t *&p, uint16_t v) { reg_word(p, v, v, v); }

// Control pattern of one row period: the scan pulses, no pixel data.
void period_words(uint16_t *out, const Timing &t, int index) {
  const Period pd = period(t, index == 0);
  // The '1' for row 0 enters the decoder chain once per scan cycle; every
  // other shift moves it on by one row.
  const uint16_t select = static_cast<uint16_t>((t.rck_pulse ? BIT_B : 0) |
                                                ((index % kScan) == 0 ? BIT_C : 0));
  for (int c = 0; c < t.row_clks; ++c) {
    uint16_t v = 0;
    if (c >= pd.pulse && c < pd.pulse + pulse_clks(t))
      v = static_cast<uint16_t>(select | (c >= pd.pulse + t.b_lead ? BIT_A : 0));
    if (c >= pd.oe && c < pd.oe + pd.oe_clks) v = static_cast<uint16_t>(v | BIT_ROW);
    out[c] = v;
  }
}

void gray(uint16_t v[3], uint16_t c, const uint16_t lut[256]) {
  const uint8_t r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
  v[0] = lut[(r << 3) | (r >> 2)];
  v[1] = lut[(g << 2) | (g >> 4)];
  v[2] = lut[(b << 3) | (b >> 2)];
}

}  // namespace

int a_clks_for(uint32_t pclk_hz) {
  // 600 ns of DCK high: the 500 ns minimum with a fifth to spare for clock
  // jitter and the board's buffers, and never shorter than an OE pulse.
  const int n = static_cast<int>((pclk_hz * 6u + 9999999u) / 10000000u);
  return std::min(std::max(n, 4), 24);
}

const Reg *registers(int *count) {
#if ICN_REGS == 313
  constexpr auto &table = kRegsDp32020;
#elif ICN_REGS == 18
  constexpr auto &table = kRegsDp32020B;
#elif ICN_REGS == 0
  constexpr auto &table = kRegsDmd;
#else
#error "ICN_REGS: 313 (DP32020), 18 (DP32020B) or 0 (the DMD_STM32 table)"
#endif
  *count = static_cast<int>(sizeof(table) / sizeof(table[0]));
  return table;
}

bool layout(const Timing &t, Layout *out) {
  if (t.row_clks < kMinRowClks || t.row_clks > kPassClks || t.a_clks < 1 || t.b_lead < 1 ||
      t.oe_clks < 1 || t.first_oe_clks < 1 || t.quiet_clks < 0)
    return false;
  for (bool first : {false, true}) {
    const Period p = period(t, first);
    if (p.pulse + pulse_clks(t) > t.row_clks || p.oe + p.oe_clks > t.row_clks) return false;
  }
  // an OE pulse that outlasts the DCK blanking would leave the line changing on a lit row
  if (t.order == Order::OeInDck && t.a_clks < t.oe_clks) return false;
  const size_t raw = raw_data_words(t.row_clks);
  out->periods = static_cast<int>(raw / t.row_clks);
  out->data_words = static_cast<int>(align_words(raw));
  out->train_words = static_cast<int>(align_words(t.quiet_clks + kTrainBody));
  return true;
}

size_t max_data_words() {
  size_t best = 0;
  for (int r = kMinRowClks; r <= kPassClks; ++r) best = std::max(best, align_words(raw_data_words(r)));
  return best;
}

void build_lut(uint16_t lut[256], int brightness_percent, int bits) {
  if (brightness_percent < 0) brightness_percent = 0;
  if (brightness_percent > 100) brightness_percent = 100;
  bits = std::min(std::max(bits, 1), kBits);
  const float out_max = static_cast<float>((1u << bits) - 1u);
  for (int c = 0; c < 256; ++c) {
    const float v = c * brightness_percent / 255.0f;  // CIE L* 0..100
    const float y = (v <= 8.0f) ? v / 902.3f : powf((v + 16.0f) / 116.0f, 3.0f);
    lut[c] = static_cast<uint16_t>(lroundf(out_max * y));
  }
}

void build_train(uint16_t *out, const Timing &t, const Reg &reg) {
  Layout lay;
  layout(t, &lay);
  uint16_t *p = out;
  const auto idle = [&](int n) { while (n--) *p++ = 0; };
  const auto lat = [&](int n) { while (n--) *p++ = BIT_LAT; };

  idle(t.quiet_clks);
  idle(1);
  lat(kVSync);
  idle(kCmdPad);
  lat(kPreAct1);
  idle(kCmdPad);
  lat(kPreAct2);
  idle(kCmdPad);
  reg_word(p, kWrap0);
  reg_word(p, kWrap1);
  reg_word(p, reg.r, reg.g, reg.b);
  reg_word(p, kWrap2);
  reg_word(p, kWrap3);
  idle(kCmdPad);
  memset(p, 0, static_cast<size_t>(lay.train_words - static_cast<int>(p - out)) * sizeof(uint16_t));
}

void build_scan(uint16_t *out, const Timing &t, bool keep_data) {
  Layout lay;
  layout(t, &lay);
  // the pixel bits and the data latch of each pass belong to encode()
  const uint16_t keep = keep_data ? static_cast<uint16_t>(kDataMask | BIT_LAT) : 0;
  uint16_t tmp[kPassClks];
  for (int i = 0; i < lay.periods; ++i) {
    period_words(tmp, t, i);
    uint16_t *p = out + static_cast<size_t>(i) * t.row_clks;
    for (int c = 0; c < t.row_clks; ++c) p[c] = static_cast<uint16_t>((p[c] & keep) | tmp[c]);
  }
  // alignment padding at the end: no scan pulses there
  memset(out + static_cast<size_t>(lay.periods) * t.row_clks, 0,
         static_cast<size_t>(lay.data_words - lay.periods * t.row_clks) * sizeof(uint16_t));
}

void encode(uint16_t *data, const Timing &t, const uint16_t *rgb565, const uint16_t lut[256],
            bool mirror_x, int row_offset) {
  // The scan repeats every kScan row periods, so its control words are kept
  // for one cycle in internal RAM and copied over the pixel words without
  // reading the buffer first: a pass that starts inside the cycle wraps
  // around. That halves the memory traffic of a frame, which matters when
  // the buffer is PSRAM that a DMA is reading at the same time. Pass 0 is the
  // exception: it runs in the first period of a frame, which is not an
  // ordinary one, and is merged by reading.
  static uint16_t cycle[kScan * kPassClks];
  const int cycle_len = kScan * t.row_clks;
  for (int i = 0; i < kScan; ++i) period_words(cycle + i * t.row_clks, t, kScan + i);

  const int shift = ((row_offset % kScan) + kScan) % kScan;
  for (int y = 0; y < kScan; ++y) {
    const size_t pass0 = static_cast<size_t>(((y + shift) % kScan) * kBits) * kPassClks;
    for (int k = 0; k < kBits; ++k) {
      uint16_t *pass = data + pass0 + static_cast<size_t>(k) * kPassClks;
      const bool first = pass == data;  // pass 0
      const int ctrl = static_cast<int>(((pass - data) / kPassClks * kPassClks) % cycle_len);
      if (first) pass[kPassClks - 1] = static_cast<uint16_t>(pass[kPassClks - 1] | BIT_LAT);
      for (int c = 0; c < kChips; ++c) {
        int x = c * kBits + k;
        if (mirror_x) x = kWidth - 1 - x;
        uint16_t v[6];
        gray(v, rgb565[static_cast<size_t>(y) * kWidth + x], lut);
        gray(v + 3, rgb565[static_cast<size_t>(y + kScan) * kWidth + x], lut);
        uint16_t *w = pass + c * kBits;
        for (int j = 0; j < kBits; ++j) {
          const int b = kBits - 1 - j;  // MSB first
          uint16_t m = 0;
          if ((v[0] >> b) & 1) m |= dp3364s::BIT_R1;
          if ((v[1] >> b) & 1) m |= dp3364s::BIT_G1;
          if ((v[2] >> b) & 1) m |= dp3364s::BIT_B1;
          if ((v[3] >> b) & 1) m |= dp3364s::BIT_R2;
          if ((v[4] >> b) & 1) m |= dp3364s::BIT_G2;
          if ((v[5] >> b) & 1) m |= dp3364s::BIT_B2;
          uint16_t base;
          if (first) {
            base = static_cast<uint16_t>(w[j] & ~kDataMask);
          } else {
            int ci = ctrl + c * kBits + j;
            if (ci >= cycle_len) ci -= cycle_len;
            base = cycle[ci];
            if (c == kChips - 1 && j == kBits - 1) base = static_cast<uint16_t>(base | BIT_LAT);
          }
          w[j] = static_cast<uint16_t>(base | m);
        }
      }
    }
  }
}

}  // namespace icn1065
