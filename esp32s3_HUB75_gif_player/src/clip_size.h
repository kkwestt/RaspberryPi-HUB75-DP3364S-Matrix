// Frame size coded in a clip's file name.
//
// The web page ends the names it makes with "_<W>x<H>_rgb565.bin", and that
// last token is the one to read: the clip's own name in front of it may carry
// a size of its own. A 128x64 GIF put on a 160x80 panel becomes
// "robot_128x64_160x80_rgb565.bin", and the first "WxH" in that is the GIF's,
// not the clip's. Names without the suffix (older files) are read by their
// first "<W>x<H>", as before.
#pragma once

#include <ctype.h>
#include <stddef.h>
#include <string.h>

namespace clip {

// "<W>x<H>" ending at `end` (one past the last digit of H), not starting
// before `from`. With underscore_before, the W must follow a '_' or start the
// name; that keeps "x12x34" from being read as 12x34.
inline bool size_ending_at(const char *name, size_t from, size_t end, bool underscore_before, int *w, int *h) {
  size_t b = end, a = b;
  while (a > from && isdigit(static_cast<unsigned char>(name[a - 1]))) --a;
  if (a == b || a == from) return false;
  if (name[a - 1] != 'x' && name[a - 1] != 'X') return false;
  const size_t e = a - 1;  // the 'x'; W ends here
  size_t s = e;
  while (s > from && isdigit(static_cast<unsigned char>(name[s - 1]))) --s;
  if (s == e) return false;
  if (underscore_before && s > from && name[s - 1] != '_') return false;
  if (b - a > 5 || e - s > 5) return false;  // not a pixel count
  int pw = 0, ph = 0;
  for (size_t i = s; i < e; ++i) pw = pw * 10 + (name[i] - '0');
  for (size_t i = a; i < b; ++i) ph = ph * 10 + (name[i] - '0');
  *w = pw;
  *h = ph;
  return true;
}

inline bool fits(int w, int h, size_t max_frame_bytes) {
  return w > 0 && h > 0 && static_cast<size_t>(w) * static_cast<size_t>(h) * 2 <= max_frame_bytes;
}

inline bool same(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; ++i)
    if (tolower(static_cast<unsigned char>(a[i])) != b[i]) return false;
  return true;
}

// The size the web page appended: the "<W>x<H>" right before "_rgb565".
inline bool size_from_suffix(const char *name, size_t max_frame_bytes, int *w, int *h) {
  static const char kSuffix[] = "_rgb565";
  const size_t len = strlen(name), n = sizeof(kSuffix) - 1;
  if (len < n) return false;
  for (size_t k = len - n + 1; k-- > 0;) {  // last occurrence first
    if (!same(name + k, kSuffix, n)) continue;
    int pw = 0, ph = 0;
    if (size_ending_at(name, 0, k, true, &pw, &ph) && fits(pw, ph, max_frame_bytes)) {
      *w = pw;
      *h = ph;
      return true;
    }
    return false;  // the suffix is there, so the size is that token or nothing
  }
  return false;
}

// Any "<W>x<H>" with digits on both sides of the x, the first one winning.
inline bool size_first_anywhere(const char *name, size_t max_frame_bytes, int *w, int *h) {
  const size_t len = strlen(name);
  for (size_t i = 1; i + 1 < len; ++i) {
    if (name[i] != 'x' && name[i] != 'X') continue;
    size_t s = i;
    while (s > 0 && isdigit(static_cast<unsigned char>(name[s - 1]))) --s;  // start of the W digits
    size_t e = i + 1;
    while (e < len && isdigit(static_cast<unsigned char>(name[e]))) ++e;  // one past the H digits
    int pw = 0, ph = 0;
    if (e == i + 1 || !size_ending_at(name, s, e, false, &pw, &ph)) continue;
    if (fits(pw, ph, max_frame_bytes)) {
      *w = pw;
      *h = ph;
      return true;
    }
  }
  return false;
}

}  // namespace clip
