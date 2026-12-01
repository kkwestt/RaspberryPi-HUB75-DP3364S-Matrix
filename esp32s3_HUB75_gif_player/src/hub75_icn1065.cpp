#include "hub75_icn1065.h"

#include <Arduino.h>
#include <string.h>

#include "dp3364s.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "hal/dma_types.h"
#include "hal/gpio_hal.h"
#include "soc/gpio_sig_map.h"
#include "soc/io_mux_reg.h"
#include "soc/lcd_cam_struct.h"
#include "soc/gdma_struct.h"
#include <stdio.h>
#include "esp_private/gdma.h"
#include "rom/ets_sys.h"

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
#include "esp_private/periph_ctrl.h"
#include "esp_cache.h"
#else
#include "driver/periph_ctrl.h"
#include "esp32s3/rom/cache.h"
#endif

// Tuning, all build flags of the waveshare_p2 env.
//
// Gray bits of the LED word, the bits above it stay 0. The module's receiver
// card runs 13-bit gray; 12 is half as bright on it. The settings page
// changes this at runtime.
#ifndef ICN_GRAY_BITS
#define ICN_GRAY_BITS 13
#endif
// Scan lines to move the picture by: 1 if every row shows the row below it
// (the driver's row pointer one line ahead of the decoder), -1 the other way.
#ifndef ICN_ROW_OFFSET
#define ICN_ROW_OFFSET 0
#endif
// 1 if the picture comes out mirrored: the panel's chip chain runs the other way.
#ifndef ICN_MIRROR_X
#define ICN_MIRROR_X 0
#endif
// Diagnostics: ICN_DIAG_WHITE lights every LED full on whatever the image;
// ICN_DIAG_CYCLE steps every 6 s through the variants further down (row
// period, gray depth, CLK) and shows the index as a row of dark squares.
#ifndef ICN_DIAG_WHITE
#define ICN_DIAG_WHITE 0
#endif
#ifndef ICN_DIAG_CYCLE
#define ICN_DIAG_CYCLE 0
#endif

namespace {

constexpr size_t kPsramAlign = 64;   // GDMA external-memory block size
constexpr size_t kChunkPsram = 4032; // <= 4095, multiple of 64

gdma_channel_handle_t g_dma = nullptr;

size_t chunks_for(size_t bytes, size_t chunk) { return (bytes + chunk - 1) / chunk; }

void fill_desc(void *buf, size_t bytes, size_t chunk, dma_descriptor_t *&next_free) {
  uint8_t *p = static_cast<uint8_t *>(buf);
  while (bytes) {
    const size_t n = bytes > chunk ? chunk : bytes;
    dma_descriptor_t *cur = next_free++;
    cur->dw0.size = n;
    cur->dw0.length = n;
    cur->dw0.suc_eof = 0;
    cur->dw0.owner = DMA_DESCRIPTOR_BUFFER_OWNER_DMA;
    cur->buffer = p;
    cur->next = next_free;
    p += n;
    bytes -= n;
  }
}

void route_pin(int pin, int signal) {
  if (pin < 0) return;
  gpio_hal_iomux_func_sel(GPIO_PIN_MUX_REG[pin], PIN_FUNC_GPIO);
  gpio_set_direction(static_cast<gpio_num_t>(pin), GPIO_MODE_OUTPUT);
  gpio_set_drive_capability(static_cast<gpio_num_t>(pin), GPIO_DRIVE_CAP_3);
  esp_rom_gpio_connect_out_signal(pin, signal, false, false);
}

// LCD_CAM clock: PCLK = 160 MHz / div_num. Returns the frequency actually set.
uint32_t configureClock(uint32_t pclk_hz) {
  uint32_t div_num = 160000000u / pclk_hz;
  if (div_num < 2) div_num = 2;
  if (div_num > 255) div_num = 255;
  LCD_CAM.lcd_clock.clk_en = 1;
  LCD_CAM.lcd_clock.lcd_clk_sel = 3;
  LCD_CAM.lcd_clock.lcd_clkm_div_num = div_num;
  LCD_CAM.lcd_clock.lcd_clkm_div_a = 1;
  LCD_CAM.lcd_clock.lcd_clkm_div_b = 0;
  LCD_CAM.lcd_clock.lcd_clkcnt_n = 1;
  LCD_CAM.lcd_clock.lcd_clk_equ_sysclk = 1;
  LCD_CAM.lcd_clock.lcd_ck_idle_edge = 0;
  LCD_CAM.lcd_clock.lcd_ck_out_edge = 0;
  return 160000000u / div_num;
}

#if ICN_DIAG_CYCLE
// Variants the diagnostic cycles through, index 0 being the default of
// waveshare_p2: what tells a dim or a ghosting panel apart.
struct Variant {
  const char *name;
  int row_clks;           // clocks per scan line
  uint32_t pclk_hz;       // CLK
  int gray_bits;          // gray bits of the LED word
  icn1065::Order order;   // OE against the row select
};
constexpr Variant kVariants[] = {
    {"64clk-13bit", 64, 8000000, 13, icn1065::Order::OeInDck},
    {"64clk-OE-before-row", 64, 8000000, 13, icn1065::Order::OeThenRow},
    {"64clk-row-before-OE", 64, 8000000, 13, icn1065::Order::RowThenOe},
    {"52clk-13bit", 52, 8000000, 13, icn1065::Order::OeInDck},
    {"76clk-13bit", 76, 8000000, 13, icn1065::Order::OeInDck},
    {"96clk-13bit", 96, 8000000, 13, icn1065::Order::OeInDck},
    {"160clk-13bit", icn1065::kPassClks, 8000000, 13, icn1065::Order::OeInDck},
    {"64clk-12bit", 64, 8000000, 12, icn1065::Order::OeInDck},
    {"64clk-13bit-clk16M", 64, 16000000, 13, icn1065::Order::OeInDck},
};
constexpr int kVariantCount = sizeof(kVariants) / sizeof(kVariants[0]);
constexpr int64_t kVariantUs = 6000000;
#endif

// Above this CLK the PSRAM is busy enough that the frame's cache write-back
// goes out in pieces, with a pause after each: as one burst it starves the
// LCD's DMA and the output stops.
constexpr uint32_t kPacedFlushHz = 12000000;
constexpr size_t kFlushChunk = 4096;
constexpr uint32_t kFlushPauseUs = 150;

}  // namespace

char Icn1065Display::last_stop_info_[160] = "";

void Icn1065Display::writeBackCache(void *p, size_t bytes) {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  esp_cache_msync(p, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
#else
  Cache_WriteBack_Addr(reinterpret_cast<uint32_t>(p), bytes);
#endif
}

void Icn1065Display::rebuildLut() {
#if ICN_DIAG_WHITE
  for (uint16_t &c : lut_) c = static_cast<uint16_t>((1u << gray_bits_) - 1u);  // every LED full on
#else
  icn1065::build_lut(lut_, brightness_, gray_bits_);
#endif
}

// Descriptor ring: [train r][data] for every register of the table, looped.
bool Icn1065Display::buildRing() {
  const size_t train_bytes = static_cast<size_t>(layout_.train_words) * 2;
  const size_t data_bytes = static_cast<size_t>(layout_.data_words) * 2;
  const size_t per_frame = chunks_for(train_bytes, kChunkPsram) + chunks_for(data_bytes, kChunkPsram);
  const size_t n_desc = static_cast<size_t>(reg_count_) * per_frame;
  if (n_desc != desc_count_) {
    heap_caps_free(desc_);
    desc_ = heap_caps_calloc(n_desc, sizeof(dma_descriptor_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    desc_count_ = desc_ ? n_desc : 0;
    if (!desc_) { error_ = "out of memory for DMA descriptors"; return false; }
  }
  dma_descriptor_t *desc = static_cast<dma_descriptor_t *>(desc_);
  dma_descriptor_t *next = desc;
  for (int r = 0; r < reg_count_; ++r) {
    fill_desc(train_buf_ + static_cast<size_t>(r) * layout_.train_words, train_bytes, kChunkPsram, next);
    fill_desc(frame_buf_, data_bytes, kChunkPsram, next);
  }
  desc[n_desc - 1].next = desc;  // endless loop
  desc[n_desc - 1].dw0.suc_eof = 1;
  return true;
}

bool Icn1065Display::begin(const Hub75Pins &pins, int panels, uint32_t pclk_hz, int frames_per_init) {
  (void)panels;           // the module is always 160x80
  (void)frames_per_init;  // every frame writes one register instead
  pclk_hz_ = pclk_hz;
  regs_ = icn1065::registers(&reg_count_);
  gray_bits_ = ICN_GRAY_BITS;
  timing_ = icn1065::Timing{};
  timing_.a_clks = icn1065::a_clks_for(pclk_hz);
  rebuildLut();
#if ICN_DIAG_CYCLE
  last_frame_ = static_cast<uint16_t *>(heap_caps_calloc(1, static_cast<size_t>(kWidth) * kHeight * 2, MALLOC_CAP_8BIT));
  if (!last_frame_) { error_ = "no memory for the diagnostic frame"; return false; }
#endif

  // Bitstream in PSRAM: the trains (about 3.3 KB each) and the data phase
  // (about 205 KB). The data buffer is sized for the longest layout, so the
  // diagnostic variants fit without reallocating.
  if (!icn1065::layout(timing_, &layout_)) { error_ = "timing does not fit"; return false; }
  const size_t train_bytes = static_cast<size_t>(reg_count_) * layout_.train_words * 2;
  const size_t data_bytes = icn1065::max_data_words() * 2;
  train_buf_ = static_cast<uint16_t *>(
      heap_caps_aligned_calloc(kPsramAlign, 1, train_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  frame_buf_ = static_cast<uint16_t *>(
      heap_caps_aligned_calloc(kPsramAlign, 1, data_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!train_buf_ || !frame_buf_) { error_ = "no PSRAM for the bitstream"; return false; }
  for (int r = 0; r < reg_count_; ++r)
    icn1065::build_train(train_buf_ + static_cast<size_t>(r) * layout_.train_words, timing_, regs_[r]);
  icn1065::build_scan(frame_buf_, timing_, false);
  writeBackCache(train_buf_, train_bytes);
  writeBackCache(frame_buf_, data_bytes);
  if (!buildRing()) return false;

  // ---- LCD_CAM peripheral, i8080 mode, 16-bit bus, continuous output ----
  periph_module_enable(PERIPH_LCD_CAM_MODULE);
  periph_module_reset(PERIPH_LCD_CAM_MODULE);
  LCD_CAM.lcd_user.lcd_reset = 1;
  ets_delay_us(100);

  pclk_hz_ = configureClock(pclk_hz);
  LCD_CAM.lcd_ctrl.lcd_rgb_mode_en = 0;
  LCD_CAM.lcd_rgb_yuv.lcd_conv_bypass = 0;
  LCD_CAM.lcd_misc.lcd_next_frame_en = 0;
  LCD_CAM.lcd_misc.lcd_bk_en = 1;
  LCD_CAM.lcd_misc.lcd_vfk_cyclelen = 0;
  LCD_CAM.lcd_misc.lcd_vbk_cyclelen = 0;
  LCD_CAM.lcd_data_dout_mode.val = 0;
  LCD_CAM.lcd_user.lcd_always_out_en = 1;
  LCD_CAM.lcd_user.lcd_8bits_order = 0;
  LCD_CAM.lcd_user.lcd_bit_order = 0;
  LCD_CAM.lcd_user.lcd_byte_order = 0;
  LCD_CAM.lcd_user.lcd_2byte_en = 1;
  LCD_CAM.lcd_user.lcd_cmd = 0;
  LCD_CAM.lcd_user.lcd_dummy = 0;
  LCD_CAM.lcd_user.lcd_dummy_cyclelen = 0;
  LCD_CAM.lcd_user.lcd_dout = 1;
  LCD_CAM.lcd_user.lcd_update = 1;

  const int8_t bus[dp3364s::BUS_SIGNALS] = {pins.r1, pins.g1, pins.b1, pins.r2, pins.g2,
                                            pins.b2, pins.a,  pins.b,  pins.c,  pins.d,
                                            pins.e,  pins.lat, pins.oe};
  for (int i = 0; i < dp3364s::BUS_SIGNALS; ++i) route_pin(bus[i], LCD_DATA_OUT0_IDX + i);
  route_pin(pins.clk, LCD_PCLK_IDX);

  gdma_channel_alloc_config_t cfg = {};
  cfg.direction = GDMA_CHANNEL_DIRECTION_TX;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 1, 0)
  if (gdma_new_ahb_channel(&cfg, &g_dma) != ESP_OK) { error_ = "no GDMA channel"; return false; }
#else
  if (gdma_new_channel(&cfg, &g_dma) != ESP_OK) { error_ = "no GDMA channel"; return false; }
#endif
  gdma_connect(g_dma, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_LCD, 0));
  gdma_strategy_config_t strategy = {};
  strategy.owner_check = false;
  strategy.auto_update_desc = false;
  gdma_apply_strategy(g_dma, &strategy);
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 4, 0)
  gdma_transfer_config_t transfer = {};
  transfer.max_data_burst_size = 64;
  transfer.access_ext_mem = true;
  gdma_config_transfer(g_dma, &transfer);
#else
  gdma_transfer_ability_t ability = {};
  ability.sram_trans_align = 4;
  ability.psram_trans_align = kPsramAlign;
  gdma_set_transfer_ability(g_dma, &ability);
#endif

  startOutput();
  diag_since_us_ = esp_timer_get_time();
  Serial.printf("[icn1065] %d registers (ICN_REGS=%d), row %d clk, OE %d/%d clk, DCK %d clk, gray %d bit, "
                "%d words per frame, %u Hz\n",
                reg_count_, ICN_REGS, timing_.row_clks, timing_.oe_clks, timing_.first_oe_clks,
                timing_.a_clks, gray_bits_, layout_.train_words + layout_.data_words, (unsigned)pclk_hz_);
  return true;
}

void Icn1065Display::startOutput() {
  LCD_CAM.lcd_user.lcd_start = 0;
  gdma_stop(g_dma);
  ets_delay_us(100);
  gdma_reset(g_dma);
  ets_delay_us(1000);
  LCD_CAM.lcd_user.lcd_dout = 1;
  LCD_CAM.lcd_user.lcd_update = 1;
  LCD_CAM.lcd_misc.lcd_afifo_reset = 1;
  gdma_start(g_dma, reinterpret_cast<intptr_t>(desc_));
  ets_delay_us(100);
  LCD_CAM.lcd_user.lcd_start = 1;
}

// New line period, gray depth and CLK while running: the scan pattern is
// built again over the pixel data, the ring over the new length, and the
// output restarted. Nothing changes when the timing does not fit.
bool Icn1065Display::applyTiming(int row_clks, int gray_bits, uint32_t pclk_hz) {
  if (!frame_buf_) return false;
  icn1065::Timing t = timing_;
  t.row_clks = row_clks;
  t.a_clks = icn1065::a_clks_for(pclk_hz);
  icn1065::Layout lay;
  if (!icn1065::layout(t, &lay)) return false;
  stop();
  pclk_hz_ = configureClock(pclk_hz);
  timing_ = t;
  layout_ = lay;
  gray_bits_ = gray_bits;
  rebuildLut();
  icn1065::build_scan(frame_buf_, timing_, true);
  flushFrame();
  buildRing();
  stopped_ = false;
  startOutput();
  return true;
}

#if ICN_DIAG_CYCLE
// Switch to one variant: order of OE and row select, row period, gray depth,
// CLK. The picture comes through the new gray table right away, so the panel
// can be compared.
void Icn1065Display::applyVariant(int index) {
  const Variant &v = kVariants[index];
  const icn1065::Order was = timing_.order;
  timing_.order = v.order;
  if (!applyTiming(v.row_clks, v.gray_bits, v.pclk_hz)) {
    timing_.order = was;
    Serial.printf("[icn1065] variant %d (%s) does not fit, skipped\n", index, v.name);
    return;
  }
  diag_index_ = index;
  refreshPixels(last_frame_);
  Serial.printf("[icn1065] variant %d (%s): row %d clk, CLK %u Hz, gray %d bit, %u frames/s\n", index, v.name,
                timing_.row_clks, (unsigned)pclk_hz_, gray_bits_, (unsigned)frameRate());
}

// The variant index as a row of dark squares along picture row 0. The app may
// turn the picture, and a count survives that where a digit would not.
void Icn1065Display::stampDots() {
  const int shift = ((ICN_ROW_OFFSET % icn1065::kScan) + icn1065::kScan) % icn1065::kScan;
  for (int i = 0; i < diag_index_; ++i) {
    const int x0 = ICN_MIRROR_X ? icn1065::kWidth - 3 - (4 + 8 * i) : 4 + 8 * i;
    for (int y = 0; y < 3; ++y)
      for (int x = x0; x < x0 + 3; ++x) {
        const size_t pass = static_cast<size_t>((y + shift) % icn1065::kScan) * icn1065::kBits + x % icn1065::kBits;
        uint16_t *w = frame_buf_ + pass * icn1065::kPassClks + (x / icn1065::kBits) * icn1065::kBits;
        for (int j = 0; j < icn1065::kBits; ++j) w[j] = static_cast<uint16_t>(w[j] & ~dp3364s::DATA_MASK);
      }
  }
}
#endif  // ICN_DIAG_CYCLE

bool Icn1065Display::ensureRunning() {
  if (!g_dma || !desc_ || stopped_ || LCD_CAM.lcd_user.lcd_start) return true;
  // why it stopped is in the registers only until it starts again
  snprintf(last_stop_info_, sizeof(last_stop_info_), "CLK %u Hz, up %lld ms: %s", (unsigned)pclk_hz_,
           esp_timer_get_time() / 1000, debugState());
  startOutput();
  restarts_++;
  return false;
}

// Gray data of the picture into the data phase.
void Icn1065Display::refreshPixels(const uint16_t *rgb565) {
  icn1065::encode(frame_buf_, timing_, rgb565, lut_, ICN_MIRROR_X != 0, ICN_ROW_OFFSET);
#if ICN_DIAG_CYCLE
  stampDots();
#endif
  flushFrame();
}

// The frame leaves the cache in pieces at a high CLK; see kPacedFlushHz.
void Icn1065Display::flushFrame() {
  const size_t bytes = static_cast<size_t>(layout_.data_words) * 2;
  if (pclk_hz_ <= kPacedFlushHz) {
    writeBackCache(frame_buf_, bytes);
    return;
  }
  uint8_t *p = reinterpret_cast<uint8_t *>(frame_buf_);
  for (size_t off = 0; off < bytes; off += kFlushChunk) {
    writeBackCache(p + off, std::min(kFlushChunk, bytes - off));
    delayMicroseconds(kFlushPauseUs);
  }
}

void Icn1065Display::show(const uint16_t *rgb565) {
#if ICN_DIAG_CYCLE
  if (esp_timer_get_time() - diag_since_us_ >= kVariantUs) {
    diag_since_us_ = esp_timer_get_time();
    applyVariant((diag_index_ + 1) % kVariantCount);
  }
#endif
  if (!rgb565 || !frame_buf_) return;
#if ICN_DIAG_CYCLE
  memcpy(last_frame_, rgb565, static_cast<size_t>(kWidth) * kHeight * 2);  // for the next variant
#endif
  refreshPixels(rgb565);
}

void Icn1065Display::setBrightness(int percent) {
  brightness_ = constrain(percent, 0, 100);
  rebuildLut();
}

void Icn1065Display::stop() {
  if (!g_dma) return;
  stopped_ = true;
  LCD_CAM.lcd_user.lcd_start = 0;
  gdma_stop(g_dma);
}

const char *Icn1065Display::debugState() {
  static char buf[200];
  int ch = -1;
  if (g_dma) gdma_get_channel_id(g_dma, &ch);
  uint32_t d1 = 0, d2 = 0, park = 0, sel = 0, st = 0, iraw = 0;
  if (ch >= 0) {
    d1 = GDMA.channel[ch].out.state.dscr_addr;
    ets_delay_us(50);
    d2 = GDMA.channel[ch].out.state.dscr_addr;
    park = GDMA.channel[ch].out.link.park;
    sel = GDMA.channel[ch].out.peri_sel.sel;
    st = GDMA.channel[ch].out.state.val;
    iraw = GDMA.channel[ch].out.int_raw.val;
  }
  snprintf(buf, sizeof(buf),
           "dma ch=%d sel=%u park=%u dscr %05x->%05x state=%08x int=%08x | lcd user=%08x clock=%08x misc=%08x",
           ch, (unsigned)sel, (unsigned)park, (unsigned)d1, (unsigned)d2, (unsigned)st, (unsigned)iraw,
           (unsigned)LCD_CAM.lcd_user.val, (unsigned)LCD_CAM.lcd_clock.val, (unsigned)LCD_CAM.lcd_misc.val);
  return buf;
}

uint32_t Icn1065Display::frameRate() const {
  const uint32_t words = static_cast<uint32_t>(layout_.train_words + layout_.data_words);
  return pclk_hz_ / (words ? words : 1u);
}
