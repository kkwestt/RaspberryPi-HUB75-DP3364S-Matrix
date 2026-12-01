// Host-side check of the ICND1065 + DP32020 bitstream generator. The stream
// is read back the way the panel would see it (LAT widths, shift registers,
// decoder chain) and the picture that comes out is compared with what went in.
// It proves the generator, not the protocol: that part was taken from
// DMD_STM32, kingdo9 and nimakolahi/hub75-icn1065, see src/icn1065.h.
//
//   c++ -O2 -std=c++17 -I../src verify_icn1065.cpp ../src/icn1065.cpp -o verify_icn1065
//   ./verify_icn1065
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "dp3364s.h"
#include "icn1065.h"

using namespace icn1065;
using dp3364s::BIT_A;
using dp3364s::BIT_B;
using dp3364s::BIT_C;
using dp3364s::BIT_LAT;
using dp3364s::BIT_ROW;

namespace {

constexpr uint16_t kLanes[6] = {dp3364s::BIT_R1, dp3364s::BIT_G1, dp3364s::BIT_B1,
                                dp3364s::BIT_R2, dp3364s::BIT_G2, dp3364s::BIT_B2};
constexpr uint64_t kChainMask = (1ull << kScan) - 1;
constexpr uint16_t kGuard = 0xD1CE;

int fails = 0;
void check(bool ok, const char *what) {
  if (!ok) {
    printf("  FAIL: %s\n", what);
    ++fails;
  }
}

// State of the panel side while the stream goes through.
struct Panel {
  // ICND1065
  uint64_t hist[6][3] = {};   // last 192 clocks of every data line, newest in bit 0 of word 0
  int bit(int lane, int ago) const { return static_cast<int>((hist[lane][ago / 64] >> (ago % 64)) & 1); }
  int lat_run = 0;          // clocks with LAT high so far
  int lat_data = 0;         // of those, clocks that carried data
  int lat_hist[32] = {};    // how many LAT pulses of each width
  int cmd_dirty = 0;        // LAT 3/11/14 pulses that carried data
  int line = 0, channel = 0;  // write pointer, reset by VSYNC
  uint16_t image[kScan][kBits][kChips][6] = {};
  std::vector<uint16_t> regs[3];

  // DP32020
  uint64_t chain = 0;       // one bit per row; a '1' enters on DIN. Survives frames.
  int prev_a = 0, prev_oe = 0, b_run = 0, c_run = 0, a_high = 0;
  bool c_at_edge = false;
  int a_min = 9999, a_max = 0, b_lead_min = 9999, c_lead_min = 9999, hold_bad = 0;
  int shifts = 0, ones_in = 0, rows_bad = 0;
  std::vector<int> row_at_shift;

  // ICND1065 row switch
  int oe_high = 0, oe_first_width = -1, oe_bad = 0, oe_count = 0;
  int control_in_train = 0;

  // clocks of the data phase so far, to tell the first period from the rest
  int row_clks = 0;
  long long data_clk = 0;
  int oe_on_lit_row = 0;  // regular periods: OE high while DCK is low

  void reset_frame() {
    memset(lat_hist, 0, sizeof(lat_hist));
    lat_data = cmd_dirty = 0;
    for (auto &r : regs) r.clear();
    a_min = 9999;
    a_max = 0;
    b_lead_min = c_lead_min = 9999;
    hold_bad = shifts = ones_in = rows_bad = 0;
    row_at_shift.clear();
    b_run = c_run = 0;
    oe_high = 0;
    oe_first_width = -1;
    oe_bad = oe_count = control_in_train = 0;
    data_clk = 0;
    oe_on_lit_row = 0;
  }

  void clock(uint16_t w, bool in_train) {
    for (int l = 0; l < 6; ++l) {
      hist[l][2] = (hist[l][2] << 1) | (hist[l][1] >> 63);
      hist[l][1] = (hist[l][1] << 1) | (hist[l][0] >> 63);
      hist[l][0] = (hist[l][0] << 1) | ((w & kLanes[l]) ? 1 : 0);
    }
    if (w & BIT_LAT) {
      ++lat_run;
      if (w & dp3364s::DATA_MASK) ++lat_data;
    } else if (lat_run) {
      latch(lat_run, lat_data);
      lat_run = lat_data = 0;
    }
    if (in_train) {
      if (w & (BIT_ROW | BIT_A | BIT_B | BIT_C)) ++control_in_train;
      return;
    }
    // DP32020: DIN is taken at the rising edge of DCK and must stay put for
    // the hold time; RCK leads DCK and both fall together.
    b_run = (w & BIT_B) ? b_run + 1 : 0;
    c_run = (w & BIT_C) ? c_run + 1 : 0;
    if ((w & BIT_ROW) && !(w & BIT_A) && data_clk >= row_clks) ++oe_on_lit_row;
    ++data_clk;
    if ((w & BIT_A) && !prev_a) {
      const bool din = (w & BIT_C) != 0;
      chain = ((chain << 1) | (din ? 1 : 0)) & kChainMask;
      ++shifts;
      ones_in += din;
      c_at_edge = din;
      // how many clocks RCK, and DIN when it is a '1', were high before the edge
      b_lead_min = std::min(b_lead_min, ((w & BIT_B) ? b_run : 1) - 1);
      if (din) c_lead_min = std::min(c_lead_min, c_run - 1);
      row_at_shift.push_back(chain ? __builtin_ctzll(chain) : -1);
      rows_bad += __builtin_popcountll(chain) != 1;
    }
    if (w & BIT_A) {
      ++a_high;
      hold_bad += (((w & BIT_C) != 0) != c_at_edge);
    } else if (prev_a) {
      a_min = std::min(a_min, a_high);
      a_max = std::max(a_max, a_high);
      a_high = 0;
    }
    if ((w & BIT_ROW) && !prev_oe) ++oe_count;
    if (w & BIT_ROW) ++oe_high;
    if (!(w & BIT_ROW) && prev_oe) {
      if (oe_first_width < 0) oe_first_width = oe_high;
      else if (oe_high != 4) ++oe_bad;
      oe_high = 0;
    }
    prev_a = (w & BIT_A) ? 1 : 0;
    prev_oe = (w & BIT_ROW) ? 1 : 0;
  }

  void latch(int width, int data_clocks) {
    ++lat_hist[width & 31];
    if (width == 3 || width == 11 || width == 14) {
      cmd_dirty += data_clocks != 0;
      if (width == 3) line = channel = 0;  // VSYNC
      return;
    }
    if (width == 5) {  // register: the word just shifted, per lane
      // latch() runs one clock after the LAT clock, so the LAT clock is 1 back
      for (int l = 0; l < 3; ++l) {
        uint16_t v = 0;
        for (int j = 0; j < 16; ++j) v = static_cast<uint16_t>(v | (bit(l, j + 1) << j));
        regs[l].push_back(v);
      }
      return;
    }
    if (width != 1) return;
    for (int l = 0; l < 6; ++l)
      for (int c = 0; c < kChips; ++c) {
        uint16_t v = 0;
        // MSB first: value bit j of chip c went out kBits before the last bit of that chip
        for (int j = 0; j < 16; ++j)
          v = static_cast<uint16_t>(v | (bit(l, kPassClks - kBits - c * kBits + j + 1) << j));
        if (line < kScan && channel < kBits) image[line][channel][c][l] = v;
      }
    if (++channel == kBits) {
      channel = 0;
      ++line;
    }
  }
};

uint16_t test_pixel(int x, int y) {
  const uint8_t r = static_cast<uint8_t>((x * 7 + y * 3) ^ (x >> 2));
  const uint8_t g = static_cast<uint8_t>(x * 5 + 13 * y + 1);
  const uint8_t b = static_cast<uint8_t>((255 - x * 3) ^ (y * 11));
  return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

uint8_t expand(uint16_t c565, int rgb) {
  const uint8_t r = (c565 >> 11) & 0x1F, g = (c565 >> 5) & 0x3F, b = c565 & 0x1F;
  switch (rgb) {
    case 0: return static_cast<uint8_t>((r << 3) | (r >> 2));
    case 1: return static_cast<uint8_t>((g << 2) | (g >> 4));
    default: return static_cast<uint8_t>((b << 3) | (b >> 2));
  }
}

const char *order_name(Order o) {
  switch (o) {
    case Order::OeInDck: return "inside DCK";
    case Order::OeThenRow: return "before the row select";
    case Order::RowThenOe: return "after the row select";
  }
  return "?";
}

void run(const char *name, Timing t, int row_offset, bool mirror) {
  printf("%s (row %d clk, OE %s, DCK %d, RCK %s, quiet %d, offset %+d, mirror %d)\n", name, t.row_clks,
         order_name(t.order), t.a_clks, t.rck_pulse ? "pulse" : "low", t.quiet_clks, row_offset, mirror ? 1 : 0);
  Layout lay;
  if (!layout(t, &lay)) { check(false, "layout rejected"); return; }
  check(lay.periods % kScan == 0, "periods are whole scan cycles");
  check(lay.data_words % kAlign == 0 && lay.train_words % kAlign == 0, "lengths are PSRAM aligned");
  check(static_cast<size_t>(kPasses) * kPassClks <= static_cast<size_t>(lay.periods) * t.row_clks,
        "data passes fit in the periods");

  std::vector<uint16_t> data(static_cast<size_t>(lay.data_words) + 1, kGuard);
  icn1065::build_scan(data.data(), t, false);
  check(data[lay.data_words] == kGuard, "build_scan stayed in data_words");
  uint16_t lut[256];
  icn1065::build_lut(lut, 100, 12);
  std::vector<uint16_t> pic(static_cast<size_t>(kWidth) * kHeight);
  for (int y = 0; y < kHeight; ++y)
    for (int x = 0; x < kWidth; ++x) pic[static_cast<size_t>(y) * kWidth + x] = test_pixel(x, y);
  icn1065::encode(data.data(), t, pic.data(), lut, mirror, row_offset);
  check(data[lay.data_words] == kGuard, "encode stayed in data_words");

  int reg_count = 0;
  const Reg *regs = icn1065::registers(&reg_count);
  check(reg_count > 1, "register table is not empty");
  Panel p;
  bool ok = true;
  for (int f = 0; f < reg_count + 2; ++f) {  // more than a turn of the ring
    // once in the middle: rebuild the scan pattern over the existing pixels
    if (f == 1) {
      std::vector<uint16_t> before(data.begin(), data.begin() + lay.data_words);
      icn1065::build_scan(data.data(), t, true);
      size_t diff = 0;
      for (size_t i = 0; i < before.size(); ++i) diff += before[i] != data[i];
      check(diff == 0, "rebuilding the scan pattern keeps the pixels");
    }
    std::vector<uint16_t> train(static_cast<size_t>(lay.train_words) + 1, kGuard);
    icn1065::build_train(train.data(), t, regs[f % reg_count]);
    check(train[lay.train_words] == kGuard, "build_train stayed in train_words");
    p.reset_frame();
    p.row_clks = t.row_clks;
    for (int i = 0; i < lay.train_words; ++i) p.clock(train[i], true);
    for (int i = 0; i < lay.data_words; ++i) p.clock(data[i], false);
    p.clock(0, true);  // first quiet clock of the next train: closes the last latch

    const Reg want = regs[f % reg_count];
    const uint16_t wr[3][5] = {{0x00aa, 0x01aa, want.r, 0x0055, 0x0155},
                               {0x00aa, 0x01aa, want.g, 0x0055, 0x0155},
                               {0x00aa, 0x01aa, want.b, 0x0055, 0x0155}};
    bool f_ok = true;
    f_ok &= p.lat_hist[1] == kPasses && p.lat_hist[5] == 5 && p.lat_hist[3] == 1 && p.lat_hist[11] == 1 &&
             p.lat_hist[14] == 1;
    for (int w = 0; w < 32; ++w)
      if (w != 1 && w != 3 && w != 5 && w != 11 && w != 14) f_ok &= p.lat_hist[w] == 0;
    f_ok &= p.cmd_dirty == 0 && p.control_in_train == 0 && p.oe_high == 0 && p.lat_run == 0;
    f_ok &= p.line == kScan && p.channel == 0;
    for (int l = 0; l < 3; ++l)
      f_ok &= p.regs[l].size() == 5 && memcmp(p.regs[l].data(), wr[l], sizeof(wr[l])) == 0;
    f_ok &= p.oe_count == lay.periods && p.oe_first_width == t.first_oe_clks && p.oe_bad == 0;
    // The lit row and the shown line can only disagree while OE is high and
    // DCK is low: with OE inside the DCK blanking that never happens.
    if (t.order == Order::OeInDck) f_ok &= p.oe_on_lit_row == 0;
    f_ok &= p.shifts == lay.periods && p.ones_in == lay.periods / kScan && p.rows_bad == 0;
    f_ok &= p.a_min == t.a_clks && p.a_max == t.a_clks && p.hold_bad == 0;
    f_ok &= p.b_lead_min == (t.rck_pulse ? t.b_lead : 0);
    f_ok &= p.c_lead_min == t.b_lead;
    for (int i = 0; i < lay.periods && i < static_cast<int>(p.row_at_shift.size()); ++i)
      f_ok &= p.row_at_shift[i] == i % kScan;  // one '1' in the chain, on the row being scanned
    // the picture: row y of the top half on R1G1B1, y + 40 on R2G2B2
    const int shift = ((row_offset % kScan) + kScan) % kScan;
    int bad = 0;
    for (int y = 0; y < kScan; ++y)
      for (int k = 0; k < kBits; ++k)
        for (int c = 0; c < kChips; ++c) {
          const int x = mirror ? kWidth - 1 - (c * kBits + k) : c * kBits + k;
          for (int h = 0; h < 2; ++h)
            for (int rgb = 0; rgb < 3; ++rgb) {
              const uint16_t want_gray = lut[expand(test_pixel(x, y + h * kScan), rgb)];
              const uint16_t got = p.image[(y + shift) % kScan][k][c][h * 3 + rgb];
              if (got != want_gray) {
                if (bad < 5)
                  printf("  pixel (%d,%d) rgb %d lane %d: got %04x want %04x\n", x, y + h * kScan, rgb,
                         h * 3 + rgb, got, want_gray);
                ++bad;
              }
            }
        }
    f_ok &= bad == 0;
    if (!f_ok) {
      printf("  frame %d: lat1 %d lat5 %d lat3 %d lat11 %d lat14 %d dirty %d ctrl_train %d | line %d ch %d | "
             "regs %zu %zu %zu | oe %d first %d bad %d on lit row %d | shifts %d ones %d rows_bad %d | a %d..%d hold %d "
             "leads B %d C %d\n",
             f, p.lat_hist[1], p.lat_hist[5], p.lat_hist[3], p.lat_hist[11], p.lat_hist[14], p.cmd_dirty,
             p.control_in_train, p.line, p.channel, p.regs[0].size(), p.regs[1].size(), p.regs[2].size(),
             p.oe_count, p.oe_first_width, p.oe_bad, p.oe_on_lit_row, p.shifts, p.ones_in, p.rows_bad, p.a_min, p.a_max,
             p.hold_bad, p.b_lead_min, p.c_lead_min);
      ok = false;
    }
  }
  check(ok, "every frame decoded as expected");
  printf("  -> %s: %d words per frame, %d periods, %zu words of data at most\n", ok ? "ok" : "FAILED",
         lay.train_words + lay.data_words, lay.periods, max_data_words());
}

}  // namespace

int main() {
  check(icn1065::a_clks_for(8000000) == 5, "DCK pulse is 600 ns at 8 MHz");
  check(icn1065::a_clks_for(16000000) == 10, "DCK pulse is 600 ns at 16 MHz");
  check(icn1065::a_clks_for(1000000) == 4, "DCK pulse has a floor: never shorter than an OE pulse");
  check(icn1065::a_clks_for(100000000) == 24, "DCK pulse has a ceiling");

  Timing t;
  run("default", t, 0, false);
  run("default, picture moved +1", t, 1, false);
  run("default, picture moved -1", t, -1, false);
  run("default, mirrored", t, 0, true);
  t.order = Order::OeThenRow;
  run("OE before the row select", t, 0, false);
  t.row_clks = 128;
  run("OE first, 128 clk rows", t, 0, false);
  t.order = Order::RowThenOe;
  run("row select first, 128 clk rows", t, 0, false);
  t.row_clks = 64;
  run("row select first, 64 clk rows: the ghosting one", t, 0, false);
  t.row_clks = 52;
  run("row select first, 52 clk rows", t, 0, false);
  t.order = Order::OeThenRow;
  run("52 clk rows, OE first", t, 0, false);
  t.row_clks = kMinRowClks;
  Layout shortest;
  check(!layout(t, &shortest), "the shortest row period does not take OE first: no room after the 12-clock pulse");
  for (Order o : {Order::OeInDck, Order::RowThenOe}) {
    t.order = o;
    run("32 clk rows", t, 0, false);
  }
  t = Timing{};
  t.a_clks = 24;
  run("24 clk DCK", t, 0, false);
  t.rck_pulse = false;
  run("RCK low", t, 0, false);
  t = Timing{};
  t.quiet_clks = 0;
  run("no quiet zone", t, 0, false);
  t.quiet_clks = 1;
  run("1 clk quiet", t, 0, false);
  t.quiet_clks = 1000;
  run("1000 clk quiet", t, 0, false);
  Layout lay;
  Timing bad = Timing{};
  bad.row_clks = kMinRowClks - 1;
  check(!layout(bad, &lay), "too short a row period is rejected");
  bad = Timing{};
  bad.row_clks = 52;
  bad.a_clks = 24;
  bad.order = Order::OeThenRow;
  check(!layout(bad, &lay), "pulses that do not fit a row period are rejected");
  printf(fails ? "\nRESULT: FAIL (%d)\n" : "\nRESULT: generator is self-consistent\n", fails);
  return fails ? 1 : 0;
}
