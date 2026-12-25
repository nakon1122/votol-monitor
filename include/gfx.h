// Tiny drawing interface used by all screens (src/ui.cpp).
// On the board it is backed by LovyanGFX (src/gfx_lgfx.cpp); on the PC by a
// recorder (tools/sim/sim_main.cpp) whose output tools/render_screens.py turns
// into the preview PNGs. Both share the same font metrics (vlw_metrics.h), so
// the previews show exactly what the screen draws.
#pragma once
#include <stdint.h>
#include <functional>
#include "fonts_vlw.h"
#include "thai_shape.h"
#include "i18n.h"
inline bool fontThai(int f) { return f == F10 || f == F11 || f == F11B || f == F13 || f == F13B || f == F15B || f == F18B; }

// Text anchors (x is left/centre/right, y is always the BASELINE).
enum Align : uint8_t { AL_L, AL_C, AL_R };

struct Gfx {
  virtual ~Gfx() {}
  virtual void fillRect(int x, int y, int w, int h, uint32_t c) = 0;
  virtual void fillRoundRect(int x, int y, int w, int h, int r, uint32_t c) = 0;
  virtual void drawRoundRect(int x, int y, int w, int h, int r, uint32_t c) = 0;
  virtual void fillCircle(int x, int y, int r, uint32_t c) = 0;
  virtual void drawLine(int x0, int y0, int x1, int y1, uint32_t c) = 0;
  virtual void fillTriangle(int x0, int y0, int x1, int y1, int x2, int y2, uint32_t c) = 0;
  // Ring sector; angles in degrees, 0 = 3 o'clock, clockwise.
  virtual void fillArc(int x, int y, int r0, int r1, float a0, float a1, uint32_t c) = 0;
  // Anti-aliased text, transparent background, y = baseline.
  virtual void textRaw(int x, int y, const char *s, int font, uint32_t c) = 0;
  // Flicker-free region: everything drawn inside fn() goes to an off-screen
  // buffer (in strips if large) that is then copied to the panel in one go.
  virtual void boxed(int x, int y, int w, int h, uint32_t bg, const std::function<void()> &fn) {
    fillRect(x, y, w, h, bg);
    fn();
  }

  // ---- helpers shared by both back-ends ----
  int textWidth(const char *s, int font);
  int capHeight(int font);  // height of 'H' above the baseline
  void text(int x, int y, const char *s, int font, uint32_t c, Align a = AL_L) {
    char buf[400];
    if (fontThai(font)) s = T(s);
    if (thai::needs(s)) s = thai::shape(s, buf, sizeof buf);
    int w = a == AL_L ? 0 : rawWidth(s, font);
    textRaw(a == AL_L ? x : a == AL_C ? x - w / 2 : x - w, y, s, font, c);
  }
  int rawWidth(const char *s, int font);  // width of already-shaped text
  // Like text(), but never wider than maxW: the end is cut and shown as ".." (long names, several faults).
  void textFit(int x, int y, const char *s, int font, uint32_t c, int maxW, Align a = AL_L) {
    if (textWidth(fontThai(font) ? T(s) : s, font) <= maxW) { text(x, y, s, font, c, a); return; }
    char b[260];
    int n = 0;
    if (fontThai(font)) s = T(s);
    while (s[n] && n < (int)sizeof b - 3) { b[n] = s[n]; n++; }
    do {
      while (n > 0 && ((uint8_t)b[n - 1] & 0xC0) == 0x80) n--;   // one whole letter
      if (n > 0) n--;
      b[n] = 0;
      b[n] = '.'; b[n + 1] = '.'; b[n + 2] = 0;
    } while (n > 0 && textWidth(b, font) > maxW);
    text(x, y, b, font, c, a);
  }
  // Vertically centred on y (uses cap height).
  void textMid(int x, int y, const char *s, int font, uint32_t c, Align a = AL_L) {
    text(x, y + capHeight(font) / 2, s, font, c, a);
  }
};
#include "vlw_metrics.h"
