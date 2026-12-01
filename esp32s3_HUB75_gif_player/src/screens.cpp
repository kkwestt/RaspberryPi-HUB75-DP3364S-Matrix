#include "screens.h"

#include <U8g2_for_Adafruit_GFX.h>
#include <stdio.h>

namespace {

U8G2_FOR_ADAFRUIT_GFX u8g2;

// The status dot used to sit here, but once every colour became the same warm
// white it marked nothing and only pushed the text 12 px to the right, which a
// single 128 px panel cannot spare. Text now starts at the margin.
constexpr int MARGIN = 2;          // empty columns on the left

// A 128 px panel fits 13 characters of 9x15 and 20 of 6x12, so the narrow
// setup gets the smaller font rather than a cut-off line.
bool narrow(const GFXcanvas16 &canvas) { return canvas.width() < 256; }

// Colours use full channel values (0 or 255): the CIE gamma table makes any
// lower value much dimmer on the LEDs (170 -> 39 % PWM).
uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }

// Everything on the panel is one warm white (~2700 K). The green/yellow/red
// state dot is warm white too now, so it marks the line rather than the state;
// change COLOR_WARM alone to go back to a cooler or brighter white.
const uint16_t COLOR_WARM = rgb(255, 180, 107);
const uint16_t COLOR_TEXT = COLOR_WARM;
const uint16_t COLOR_OK = COLOR_WARM;
const uint16_t COLOR_WAIT = COLOR_WARM;
const uint16_t COLOR_ERROR = COLOR_WARM;
const uint16_t COLOR_HINT = COLOR_WARM;

void line(GFXcanvas16 &canvas, int n, uint16_t color, const char *text) {
  const bool small = narrow(canvas);
  u8g2.setFont(small ? u8g2_font_6x12_t_cyrillic : u8g2_font_9x15_t_cyrillic);
  u8g2.setForegroundColor(color);
  const int first = small ? 12 : 16;
  const int pitch = small ? 16 : 21;
  u8g2.drawUTF8(MARGIN, first + n * pitch, text);
}

}  // namespace

void screens_begin(GFXcanvas16 &canvas) {
  u8g2.begin(canvas);
  u8g2.setFontMode(1);  // transparent background
  u8g2.setFontDirection(0);
}

void screens_draw_status(GFXcanvas16 &canvas, const StatusData &d) {
  canvas.fillScreen(0);
  char buf[96];

  // line 1: state. Wording is shorter on a narrow panel, where even 6x12
  // leaves only about 20 characters.
  const bool small = narrow(canvas);
  if (d.wifi == WIFI_CONNECTED)
    snprintf(buf, sizeof(buf), small ? "Wi-Fi ok, %d dBm" : "Wi-Fi: подключено, %d dBm", d.rssi);
  else if (d.wifi == WIFI_CONNECTING)
    snprintf(buf, sizeof(buf), small ? "Подключение %d с" : "Wi-Fi: подключение... %d с", d.connecting_s);
  else
    snprintf(buf, sizeof(buf), small ? "Сеть не задана" : "Wi-Fi: сеть не задана");
  line(canvas, 0, COLOR_TEXT, buf);

  // line 2: the network being joined
  if (d.wifi != WIFI_NOT_SET) {
    snprintf(buf, sizeof(buf), small ? "%s" : "Сеть: %s", d.ssid);
    line(canvas, 1, COLOR_TEXT, buf);
  }

  // line 3: where to open the web page
  if (d.wifi == WIFI_CONNECTED) {
    snprintf(buf, sizeof(buf), small ? "%s" : "IP: %s", d.ip);
    line(canvas, 2, COLOR_TEXT, buf);
  } else if (d.ap_on) {
    snprintf(buf, sizeof(buf), small ? "AP %s" : "Настройка: %s, %s", d.ap_ssid, d.ap_ip);
    line(canvas, d.wifi == WIFI_NOT_SET ? 1 : 2, COLOR_HINT, buf);
  }
}

void screens_draw_clock(GFXcanvas16 &canvas, const struct tm &t, bool colon_on, bool online) {
  canvas.fillScreen(0);
  const int w = canvas.width();
  char buf[32];

  // HH:MM as large as the panel allows; the colon blinks so a frozen clock is
  // obvious at a glance. Hours, colon and minutes are placed separately and the
  // colon's slot is always reserved: blanking it must not move the digits.
  u8g2.setFont(u8g2_font_logisoso32_tn);
  u8g2.setForegroundColor(COLOR_TEXT);
  char hh[4], mm[4];
  snprintf(hh, sizeof(hh), "%02d", t.tm_hour);
  snprintf(mm, sizeof(mm), "%02d", t.tm_min);
  const int wh = u8g2.getUTF8Width(hh);
  const int wc = u8g2.getUTF8Width(":");
  const int x = (w - (wh + wc + u8g2.getUTF8Width(mm))) / 2;
  u8g2.drawUTF8(x, 40, hh);
  if (colon_on) u8g2.drawUTF8(x + wh, 40, ":");
  u8g2.drawUTF8(x + wh + wc, 40, mm);

  // Underneath: the date, or the missing network. The clock itself keeps
  // running either way, because the time comes from the RTC and not from NTP.
  // Bold, to match the weight of the time above it. 9x15B covers digits, the
  // dot and Latin letters, which is all this line ever shows; a Cyrillic string
  // here would need a different font.
  u8g2.setFont(u8g2_font_9x15B_tr);
  u8g2.setForegroundColor(COLOR_HINT);
  if (online)
    snprintf(buf, sizeof(buf), "%02d.%02d.%04d", t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
  else
    snprintf(buf, sizeof(buf), "no internet");
  const int dw = u8g2.getUTF8Width(buf);
  u8g2.drawUTF8((w - dw) / 2, 60, buf);
}

void screens_draw_ip(GFXcanvas16 &canvas, const char *ip) {
  canvas.fillScreen(0);
  const int w = canvas.width();

  u8g2.setFont(u8g2_font_9x15_t_cyrillic);
  u8g2.setForegroundColor(COLOR_TEXT);
  const char *label = "Адрес плеера";
  u8g2.drawUTF8((w - u8g2.getUTF8Width(label)) / 2, 24, label);

  // the address itself as large as it fits: 15 px on one panel, 24 px on more
  const bool wide = w >= 256;
  u8g2.setFont(wide ? u8g2_font_logisoso24_tn : u8g2_font_9x15_t_cyrillic);
  const int iw = u8g2.getUTF8Width(ip);
  u8g2.drawUTF8((w - iw) / 2, wide ? 56 : 48, ip);
}

// ---------------------------------------------------------------- boot flow
namespace {
// Centred line in the biggest font that still fits the panel's width.
void centred(GFXcanvas16 &canvas, int baseline, uint16_t color, const char *text, bool big) {
  u8g2.setFont(big ? u8g2_font_9x15B_tr : u8g2_font_6x12_t_cyrillic);
  u8g2.setForegroundColor(color);
  u8g2.drawUTF8((canvas.width() - u8g2.getUTF8Width(text)) / 2, baseline, text);
}

void centred_cyr(GFXcanvas16 &canvas, int baseline, uint16_t color, const char *text, bool big) {
  u8g2.setFont(big ? u8g2_font_9x15_t_cyrillic : u8g2_font_6x12_t_cyrillic);
  u8g2.setForegroundColor(color);
  u8g2.drawUTF8((canvas.width() - u8g2.getUTF8Width(text)) / 2, baseline, text);
}
}  // namespace

void screens_draw_boot(GFXcanvas16 &canvas, int panels) {
  canvas.fillScreen(0);
  const bool big = canvas.width() >= 256;
  char buf[48];
  centred_cyr(canvas, big ? 28 : 26, COLOR_TEXT, "LED-плеер", true);
  snprintf(buf, sizeof(buf), "%dx%d", canvas.width(), canvas.height());
  centred(canvas, big ? 52 : 44, COLOR_HINT, buf, big);
  (void)panels;
}

void screens_draw_joining(GFXcanvas16 &canvas, const char *ssid, int seconds) {
  canvas.fillScreen(0);
  const bool big = canvas.width() >= 256;
  char buf[48];
  centred_cyr(canvas, big ? 22 : 18, COLOR_TEXT, "Подключение", big);
  centred(canvas, big ? 42 : 34, COLOR_TEXT, ssid, big);
  snprintf(buf, sizeof(buf), "%d s", seconds);
  centred(canvas, big ? 60 : 50, COLOR_HINT, buf, false);
}

void screens_draw_ap(GFXcanvas16 &canvas, const char *ssid, const char *ip) {
  canvas.fillScreen(0);
  const bool big = canvas.width() >= 256;
  centred_cyr(canvas, big ? 20 : 16, COLOR_TEXT, "Нет сети. Настройка:", false);
  centred(canvas, big ? 42 : 34, COLOR_TEXT, ssid, big);
  centred(canvas, big ? 60 : 50, COLOR_HINT, ip, false);
}
