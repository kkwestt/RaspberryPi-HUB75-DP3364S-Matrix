// Host-side check of the clip name parser, src/clip_size.h.
//
//   c++ -O2 -std=c++17 -I../src verify_clip_size.cpp -o /tmp/verify_clip_size
//   /tmp/verify_clip_size
#include <stdio.h>

#include "clip_size.h"

namespace {

constexpr size_t kMaxFrameBytes = static_cast<size_t>(128) * 8 * 64 * 2;  // as in player.cpp
int fails = 0;

// What Player::video_dimensions() does: the token the web page appended, else
// the first WxH in the name, else the build default.
void dims(const char *name, int *w, int *h) {
  *w = 384;
  *h = 64;
  clip::size_from_suffix(name, kMaxFrameBytes, w, h) || clip::size_first_anywhere(name, kMaxFrameBytes, w, h);
}

void expect(const char *name, int w, int h) {
  int gw = 0, gh = 0;
  dims(name, &gw, &gh);
  const bool ok = gw == w && gh == h;
  printf("  %-46s -> %4dx%-4d %s\n", name, gw, gh, ok ? "" : "  FAIL");
  fails += !ok;
}

}  // namespace

int main() {
  printf("names made by the web page\n");
  expect("robotics_ai_128x64_160x80_rgb565.bin", 160, 80);  // the GIF's own size must not win
  expect("pusheen_party_384x64_rgb565.bin", 384, 64);
  expect("clip_160x80_rgb565.BIN", 160, 80);
  expect("clip_160X80_rgb565.bin", 160, 80);
  expect("160x80_rgb565.bin", 160, 80);
  expect("x16x8_clip_160x80_rgb565.bin", 160, 80);
  expect("clip_160x80_rgb565", 160, 80);       // extension cut off
  expect("video_2000x2000_rgb565.bin", 384, 64);  // more than a frame buffer

  printf("the suffix without a usable size in front\n");
  expect("clip_rgb565.bin", 384, 64);
  expect("rgb565.bin", 384, 64);
  expect("clip_123456x2_rgb565.bin", 384, 64);  // not a pixel count
  expect("clip_0x5_rgb565.bin", 384, 64);
  expect("clip16x8_rgb565.bin", 16, 8);       // not the page's token: read like an older name
  expect("a.bin", 384, 64);
  expect("", 384, 64);

  printf("older names without the suffix\n");
  expect("clip_128x64.bin", 128, 64);
  expect("128x64.bin", 128, 64);
  expect("cat.bin", 384, 64);
  expect("3x_panel.bin", 384, 64);  // no digits after the x
  expect("x64.bin", 384, 64);
  expect("clip_100000x2.bin", 384, 64);  // over the frame limit

  printf(fails ? "\nRESULT: FAIL (%d)\n" : "\nRESULT: clip names parse as intended\n", fails);
  return fails ? 1 : 0;
}
