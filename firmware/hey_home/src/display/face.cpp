#include "app_services.h"
#include "audio_path.h"
#include "config.h"
#include "display_face.h"
#include "hh_log.h"
#include "pins.h"

#ifndef HEY_HOME_NATIVE

#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <Arduino.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * Carousel idle face — one job per page, slide between them (face_page_t):
 *   weather    big outdoor °F + animated icon
 *   forecast   5-day highs + animated icons
 *   hourly     next 12h temp line (°F-gradient)
 *   clock      big HH:MM (+ seconds spice)
 *   sun        daylight arc, sunrise / sunset
 *   moon       phase disc + illumination
 *   news       headline ticker from the configured RSS feeds
 *   indoor     temp + humidity (chrome always; values when sensor live)
 *   aqi        US AQI + band bar + UV
 *   buddy      character reacting to current weather; one random skit per visit
 *   stocks     VOO / VXUS day % with a drawing sparkline
 *   alert      NWS alert ticker — only in rotation while an alert is active
 *   rain       next 4h nowcast, 15-min bars, NOW..4H — only while precip is on the way
 *
 * Drawing clipped to PANEL_W × PANEL_H.
 * Active timer owns the whole panel (no carousel). VA / news / alarm / alert overlay.
 */

static MatrixPanel_I2S_DMA *s_panel = nullptr;

#ifndef HEY_HOME_PANEL_W
#define HEY_HOME_PANEL_W 64
#endif
#ifndef HEY_HOME_PANEL_H
#define HEY_HOME_PANEL_H 32
#endif
static constexpr int W = HEY_HOME_PANEL_W;
static constexpr int H = HEY_HOME_PANEL_H;

static int s_page = PAGE_WX;
static int s_cur_id = PAGE_WX;
static int s_next_id = PAGE_WX;
static uint32_t s_page_ms = 0;
static uint32_t s_anim_ms = 0;
static bool s_anim = false;
static char s_last_key[72];

static uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return s_panel->color565(r, g, b); }

// ---- clipped primitives (ox = horizontal page offset for slides) ----------
static void px(int x, int y, uint16_t c, int ox) {
  x += ox;
  if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H) return;
  s_panel->drawPixel(x, y, c);
}

static void fill(int x, int y, int w, int h, uint16_t c, int ox) {
  // Clip once, then use the driver's fillRect — pixel loops made slides stutter.
  x += ox;
  if (w <= 0 || h <= 0) return;
  int x2 = x + w, y2 = y + h;
  if (x >= W || y >= H || x2 <= 0 || y2 <= 0) return;
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x2 > W) x2 = W;
  if (y2 > H) y2 = H;
  s_panel->fillRect(x, y, x2 - x, y2 - y, c);
}

static void hline(int x, int y, int w, uint16_t c, int ox) { fill(x, y, w, 1, c, ox); }
static void vline(int x, int y, int h, uint16_t c, int ox) { fill(x, y, 1, h, c, ox); }
static void rect(int x, int y, int w, int h, uint16_t c, int ox) {
  hline(x, y, w, c, ox);
  hline(x, y + h - 1, w, c, ox);
  vline(x, y, h, c, ox);
  vline(x + w - 1, y, h, c, ox);
}

static void text_at(int x, int y, const char *s, uint16_t c, uint8_t size, int ox) {
  s_panel->setTextWrap(false);
  s_panel->setTextSize(size);
  s_panel->setTextColor(c);
  s_panel->setCursor(x + ox, y);
  s_panel->print(s);
}

static int text_px(const char *s, uint8_t size) { return (int)strlen(s) * 6 * size; }

// ---- filled 5×7 @ scale — 2-cell strokes, solid blocks (no 7-seg gaps) ----
static const uint8_t kD[10][7] = {
    {0x1F, 0x1B, 0x1B, 0x1B, 0x1B, 0x1B, 0x1F},  // 0
    {0x0C, 0x1C, 0x0C, 0x0C, 0x0C, 0x0C, 0x1F},  // 1
    {0x1F, 0x03, 0x03, 0x1F, 0x18, 0x18, 0x1F},  // 2
    {0x1F, 0x03, 0x03, 0x0F, 0x03, 0x03, 0x1F},  // 3
    {0x1B, 0x1B, 0x1B, 0x1F, 0x03, 0x03, 0x03},  // 4
    {0x1F, 0x18, 0x18, 0x1F, 0x03, 0x03, 0x1F},  // 5
    {0x1F, 0x18, 0x18, 0x1F, 0x1B, 0x1B, 0x1F},  // 6
    {0x1F, 0x03, 0x03, 0x06, 0x0C, 0x0C, 0x0C},  // 7
    {0x1F, 0x1B, 0x1B, 0x1F, 0x1B, 0x1B, 0x1F},  // 8
    {0x1F, 0x1B, 0x1B, 0x1F, 0x03, 0x03, 0x1F},  // 9
};

static void dig5(int x, int y, int d, int s, uint16_t c, int ox) {
  if (d < 0 || d > 9 || s < 1) return;
  for (int r = 0; r < 7; ++r)
    for (int col = 0; col < 5; ++col)
      if (kD[d][r] & (0x10 >> col)) fill(x + col * s, y + r * s, s, s, c, ox);
}

static int draw_big_num(int x, int y, int n, int s, uint16_t c, int ox) {
  int x0 = x, adv = 5 * s + 1;
  if (n < 0) {
    fill(x, y + 3 * s, 4 * s, s, c, ox);
    x += adv;
    n = -n;
  }
  if (n > 99) n = 99;
  if (n >= 10) {
    dig5(x, y, n / 10, s, c, ox);
    x += adv;
  }
  dig5(x, y, n % 10, s, c, ox);
  return x + 5 * s - x0;
}

static int big_w(int n, int s) {
  int adv = 5 * s + 1, w = 5 * s;
  if (n < 0) {
    w += adv;
    n = -n;
  }
  if (n >= 10) w += adv;
  return w;
}

// ---- 2D weather icon animations (hero ~12×12, forecast ~11×11) ------------
static void icon_sun_core(int cx, int cy, int rad, uint16_t c, int ox) {
  int r2 = rad * rad + rad / 2;
  for (int dy = -rad; dy <= rad; ++dy)
    for (int dx = -rad; dx <= rad; ++dx)
      if (dx * dx + dy * dy <= r2) px(cx + dx, cy + dy, c, ox);
}

static void icon_sun_rays(int cx, int cy, int len, uint32_t now, uint16_t c, int ox) {
  // ~3.2s per spoke step — calm, not disco
  int step = (int)((now / 400) % 8);
  static const int8_t d[8][2] = {{0, -1}, {1, -1}, {1, 0},  {1, 1},
                                 {0, 1},  {-1, 1}, {-1, 0}, {-1, -1}};
  for (int i = 0; i < 8; ++i) {
    if (((i + step) & 1) == 0) continue;
    int k = (i + step / 2) & 7;
    px(cx + d[k][0] * len, cy + d[k][1] * len, c, ox);
    if (len > 3) px(cx + d[k][0] * (len - 1), cy + d[k][1] * (len - 1), c, ox);
  }
}

static void icon_cloud_at(int x, int y, uint16_t c, int ox) {
  for (int dy = -2; dy <= 2; ++dy)
    for (int dx = -2; dx <= 2; ++dx)
      if (dx * dx + dy * dy <= 5) px(x + 3 + dx, y + 5 + dy, c, ox);
  for (int dy = -3; dy <= 3; ++dy)
    for (int dx = -3; dx <= 3; ++dx)
      if (dx * dx + dy * dy <= 10) px(x + 7 + dx, y + 4 + dy, c, ox);
  fill(x + 1, y + 5, 9, 3, c, ox);
}

static void icon_cloud_sm(int x, int y, uint16_t c, int ox) {
  fill(x + 1, y + 4, 9, 3, c, ox);
  fill(x + 3, y + 2, 5, 2, c, ox);
  fill(x + 5, y + 1, 3, 1, c, ox);
}

static int wx_drift(uint32_t now, int period_ms, int amp) {
  int p = (int)(now % (uint32_t)period_ms);
  int half = period_ms / 2;
  int v = (p < half) ? p : (period_ms - p);
  return (v * amp * 2) / half - amp;
}

static void draw_wx_icon(int x, int y, wx_code_t code, bool ok, int ox, uint32_t now) {
  uint16_t sun = rgb(255, 205, 50), cloud = rgb(200, 205, 215), rain = rgb(80, 160, 255);
  uint16_t mist = rgb(170, 175, 185), flake = rgb(255, 255, 255);
  if (!ok) {
    rect(x + 3, y + 3, 5, 5, rgb(50, 50, 58), ox);
    return;
  }
  int drift = wx_drift(now, 3600, 1);
  switch (code) {
    case WX_CLEAR:
      icon_sun_core(x + 5, y + 5, 3, sun, ox);
      icon_sun_rays(x + 5, y + 5, 5, now, sun, ox);
      break;
    case WX_CLOUD:
      icon_sun_core(x + 8, y + 3, 2, sun, ox);
      icon_sun_rays(x + 8, y + 3, 4, now, sun, ox);
      icon_cloud_at(x + drift, y + 1, cloud, ox);
      break;
    case WX_RAIN:
      icon_cloud_at(x, y, cloud, ox);
      for (int i = 0; i < 4; ++i) {
        int ph = (int)((now / 180 + i * 5) % 5);
        px(x + 2 + i * 2, y + 8 + ph, rain, ox);
        if (ph < 4) px(x + 2 + i * 2, y + 9 + ph, rain, ox);
      }
      break;
    case WX_SNOW:
      icon_cloud_at(x, y, cloud, ox);
      for (int i = 0; i < 4; ++i) {
        int ph = (int)((now / 260 + i * 7) % 5);
        px(x + 2 + i * 2 + ((ph & 1) ? 1 : 0), y + 8 + ph, flake, ox);
      }
      break;
    case WX_STORM: {
      icon_cloud_at(x, y, rgb(120, 120, 140), ox);
      if (((now / 400) % 5) < 3) {
        uint16_t bolt = rgb(255, 230, 80);
        px(x + 6, y + 6, bolt, ox);
        px(x + 5, y + 7, bolt, ox);
        px(x + 4, y + 8, bolt, ox);
        hline(x + 4, y + 8, 3, bolt, ox);
        px(x + 5, y + 9, bolt, ox);
        px(x + 4, y + 10, bolt, ox);
      }
      for (int i = 0; i < 3; ++i) {
        int ph = (int)((now / 160 + i * 4) % 4);
        px(x + 1 + i * 3, y + 9 + ph, rain, ox);
      }
      break;
    }
    case WX_FOG:
      for (int i = 0; i < 3; ++i) {
        int dx = wx_drift(now + (uint32_t)i * 700, 4200, 2);
        hline(x + 1 + (i & 1) + dx, y + 3 + i * 3, 8, mist, ox);
      }
      break;
    default:
      rect(x + 3, y + 3, 5, 5, rgb(50, 50, 58), ox);
      break;
  }
}

static void draw_wx_icon_sm(int x, int y, wx_code_t code, bool ok, int ox, uint32_t now,
                           int phase_off) {
  uint16_t sun = rgb(255, 205, 50), cloud = rgb(200, 205, 215), rain = rgb(80, 160, 255);
  uint16_t mist = rgb(170, 175, 185), flake = rgb(255, 255, 255);
  uint32_t t = now + (uint32_t)phase_off * 180;
  if (!ok) {
    rect(x + 2, y + 2, 7, 7, rgb(50, 50, 58), ox);
    return;
  }
  int drift = wx_drift(t, 3200, 1);
  switch (code) {
    case WX_CLEAR:
      icon_sun_core(x + 5, y + 4, 3, sun, ox);
      icon_sun_rays(x + 5, y + 4, 4, t, sun, ox);
      break;
    case WX_CLOUD:
      icon_sun_core(x + 7 + drift, y + 2, 2, sun, ox);
      icon_cloud_sm(x + drift, y, cloud, ox);
      break;
    case WX_RAIN:
      icon_cloud_sm(x, y, cloud, ox);
      for (int i = 0; i < 3; ++i) {
        int ph = (int)((t / 200 + i * 3) % 4);
        vline(x + 3 + i * 2, y + 6 + ph, 2, rain, ox);
      }
      break;
    case WX_SNOW:
      icon_cloud_sm(x, y, cloud, ox);
      for (int i = 0; i < 3; ++i) {
        int ph = (int)((t / 280 + i * 5) % 4);
        px(x + 3 + i * 2 + (ph & 1), y + 6 + ph, flake, ox);
      }
      break;
    case WX_STORM: {
      icon_cloud_sm(x, y, rgb(120, 120, 140), ox);
      if (((t / 450) % 4) < 3) {
        px(x + 6, y + 5, sun, ox);
        px(x + 5, y + 6, sun, ox);
        hline(x + 4, y + 7, 3, sun, ox);
        px(x + 5, y + 8, sun, ox);
      }
      int ph = (int)((t / 180) % 3);
      px(x + 3, y + 7 + ph, rain, ox);
      px(x + 7, y + 6 + ph, rain, ox);
      break;
    }
    case WX_FOG:
      for (int i = 0; i < 3; ++i) {
        int dx = wx_drift(t + (uint32_t)i * 500, 4000, 1);
        hline(x + 1 + (i == 1 ? 1 : 0) + dx, y + 2 + i * 2, (i == 1) ? 7 : 9, mist, ox);
      }
      break;
    default:
      rect(x + 2, y + 2, 7, 7, rgb(50, 50, 58), ox);
      break;
  }
}

// 3×5 digits — two digits + gap fit in a 12px column
static const uint8_t kD3[10][5] = {
    {0x7, 0x5, 0x5, 0x5, 0x7}, {0x2, 0x6, 0x2, 0x2, 0x7}, {0x7, 0x1, 0x7, 0x4, 0x7},
    {0x7, 0x1, 0x7, 0x1, 0x7}, {0x5, 0x5, 0x7, 0x1, 0x1}, {0x7, 0x4, 0x7, 0x1, 0x7},
    {0x7, 0x4, 0x7, 0x5, 0x7}, {0x7, 0x1, 0x2, 0x2, 0x2}, {0x7, 0x5, 0x7, 0x5, 0x7},
    {0x7, 0x5, 0x7, 0x1, 0x7},
};

static void dig3(int x, int y, int d, uint16_t c, int ox) {
  if (d < 0 || d > 9) return;
  for (int r = 0; r < 5; ++r)
    for (int col = 0; col < 3; ++col)
      if (kD3[d][r] & (0x4 >> col)) px(x + col, y + r, c, ox);
}

static void draw_tiny_num(int x, int y, int n, uint16_t c, int ox) {
  if (n < 0) n = 0;
  if (n > 99) n = 99;
  if (n >= 10) {
    dig3(x, y, n / 10, c, ox);
    dig3(x + 4, y, n % 10, c, ox);
  } else {
    dig3(x + 2, y, n, c, ox);
  }
}

// 3×5 (W is 5×5) caps for the rain axis. 5×7 "NOW" would collide with "1H".
static void tiny_cap(int x, int y, char ch, uint16_t c, int ox) {
  static const uint8_t kN[5] = {0x5, 0x7, 0x7, 0x5, 0x5};
  static const uint8_t kO[5] = {0x7, 0x5, 0x5, 0x5, 0x7};
  static const uint8_t kH[5] = {0x5, 0x5, 0x7, 0x5, 0x5};
  static const uint8_t kW[5] = {0x11, 0x11, 0x15, 0x1B, 0x11};
  const uint8_t *g = nullptr;
  int bits = 3;
  if (ch == 'N') g = kN;
  else if (ch == 'O') g = kO;
  else if (ch == 'H') g = kH;
  else if (ch == 'W') {
    g = kW;
    bits = 5;
  }
  if (!g) return;
  for (int r = 0; r < 5; ++r)
    for (int col = 0; col < bits; ++col)
      if (g[r] & (1 << (bits - 1 - col))) px(x + col, y + r, c, ox);
}

static void icon_house(int x, int y, uint16_t c, int ox) {
  // 9×9 filled house — matches digit weight on indoor page
  px(x + 4, y, c, ox);
  hline(x + 3, y + 1, 3, c, ox);
  hline(x + 2, y + 2, 5, c, ox);
  hline(x + 1, y + 3, 7, c, ox);
  fill(x, y + 4, 9, 5, c, ox);
  fill(x + 3, y + 6, 3, 3, rgb(0, 0, 0), ox);  // door cutout
}

static void icon_drop(int x, int y, uint16_t c, int ox) {
  // 7×9 filled drop
  px(x + 3, y, c, ox);
  fill(x + 2, y + 1, 3, 1, c, ox);
  fill(x + 1, y + 2, 5, 2, c, ox);
  fill(x, y + 4, 7, 3, c, ox);
  fill(x + 1, y + 7, 5, 1, c, ox);
  fill(x + 2, y + 8, 3, 1, c, ox);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static uint16_t temp_color(int f) {
  if (f <= 32) return rgb(150, 195, 255);
  if (f <= 55) return rgb(240, 245, 255);
  if (f <= 75) return rgb(255, 248, 230);
  if (f <= 88) return rgb(255, 200, 90);
  return rgb(255, 115, 75);
}

static float ease(float t) {
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  return t * t * (3.0f - 2.0f * t);  // smoothstep
}

// ---- pages ----------------------------------------------------------------
static void page_dots(int active, int ox) {
  // Pill dots under content — active is a short bar, others are points.
  // ALERT and RAIN come and go, so they get no dot.
  const int n = PAGE_ALERT;
  const int gap = 4;
  const int total = (n - 1) * gap + 4;
  int x0 = (W - total) / 2;
  for (int i = 0; i < n; ++i) {
    int x = x0 + i * gap;
    if (i == active) fill(x, 30, 4, 2, rgb(210, 210, 220), ox);
    else fill(x + 1, 30, 2, 2, rgb(50, 50, 60), ox);
  }
}

static void draw_big_dash(int x, int y, int s, uint16_t c, int ox) {
  // Fat em-dash: nearly full digit width, ~2/7 of glyph height so empty
  // placeholders read as solid blocks, not hairlines.
  int h = (s <= 1) ? 2 : (s + (s + 1) / 2);  // s=2→3, s=3→5
  int mid = y + (7 * s - h) / 2;
  fill(x, mid, 5 * s, h, c, ox);
}

static void draw_page_wx(const home_state_t *s, int ox, uint32_t now) {
  int out_f = s->wx_valid ? clampi((int)lroundf(s->temp_out_c * 9.0f / 5.0f + 32.0f), -9, 99) : 0;
  const int OS = 2;  // was 3 — slightly smaller so icon+temp breathe
  const int dig_h = 7 * OS;
  if (s->wx_valid) {
    int tw = big_w(out_f, OS);
    int block = 12 + 3 + tw + 4;
    int x0 = (W - block) / 2;
    int y0 = (28 - dig_h) / 2;
    draw_wx_icon(x0, y0 + (dig_h - 12) / 2, s->wx_code, true, ox, now);
    uint16_t tc = temp_color(out_f);
    int used = draw_big_num(x0 + 15, y0, out_f, OS, tc, ox);
    rect(x0 + 15 + used + 1, y0 + 2, 3, 3, tc, ox);
  } else {
    int block = 12 + 3 + (5 * OS + 1) + (5 * OS) + 4;
    int x0 = (W - block) / 2;
    int y0 = (28 - dig_h) / 2;
    uint16_t tc = rgb(160, 160, 175);
    draw_wx_icon(x0, y0 + (dig_h - 12) / 2, WX_UNKNOWN, false, ox, now);
    draw_big_dash(x0 + 15, y0, OS, tc, ox);
    draw_big_dash(x0 + 15 + 5 * OS + 1, y0, OS, tc, ox);
    fill(x0 + 15 + 2 * (5 * OS + 1) + 1, y0 + 2, 3, 3, tc, ox);
  }
  page_dots(PAGE_WX, ox);
}

static void draw_page_forecast(const home_state_t *s, int ox, uint32_t now) {
  const int N = HEY_HOME_FC_DAYS;
  const int CW = 12;
  const int x0 = (W - N * CW) / 2;
  uint16_t pop_c = rgb(90, 170, 255);
  for (int i = 0; i < N; ++i) {
    int x = x0 + i * CW;
    bool ok = s->fc_valid;
    wx_code_t code = ok ? s->fc_code[i] : WX_UNKNOWN;
    draw_wx_icon_sm(x + 1, 0, code, ok, ox, now, i);
    if (ok) {
      int f = clampi((int)lroundf(s->fc_high_c[i] * 9.0f / 5.0f + 32.0f), -9, 99);
      draw_tiny_num(x + 2, 12, f < 0 ? 0 : f, temp_color(f), ox);
      int pop = s->fc_precip_pct[i];
      if (pop > 10) {
        if (pop > 99) pop = 99;
        // Rain chance under the high — blue tiny digits (no % glyph; won't fit)
        draw_tiny_num(x + 2, 20, pop, pop_c, ox);
      }
    } else {
      fill(x + 3, 14, 6, 2, rgb(70, 70, 80), ox);
      fill(x + 3, 22, 6, 2, rgb(50, 50, 60), ox);
    }
  }
  page_dots(PAGE_FC, ox);
}

static void draw_page_clock(const home_state_t *s, int ox, uint32_t now) {
  // Black field, centered time, labels below digits (no overlap), thin second sweep.
  bool ok = s->clock_valid;
  int sec = ok ? s->second : 0;
  int breath = (int)((now / 20) % 100);
  if (breath > 50) breath = 100 - breath;
  uint8_t colon_v = (uint8_t)(160 + (breath * 95) / 50);
  uint16_t cc = ok ? rgb(255, 240, 215) : rgb(150, 145, 135);
  uint16_t colon_c = ok ? rgb(colon_v, (uint8_t)(colon_v * 230 / 255), (uint8_t)(colon_v * 200 / 255))
                        : rgb(110, 105, 95);
  uint16_t mute = ok ? rgb(140, 130, 115) : rgb(70, 70, 75);
  uint16_t bar_fg = ok ? rgb(255, 170, 70) : rgb(80, 75, 70);

  int h = 0, m = 0;
  if (ok) {
    h = s->hour;
    if (s->use_12h) {
      h %= 12;
      if (h == 0) h = 12;
    }
    m = s->minute;
  }

  const int CS = 2;
  const int gap = 2;
  const int colon_w = 4;
  const int dw = 5 * CS;
  const int adv = dw + gap;
  int w = 2 * adv + colon_w + 2 * adv - gap;
  int x = (W - w) / 2;
  const int y = 2;  // digits only in the top band; labels live under them

  if (!ok) {
    draw_big_dash(x, y, CS, cc, ox);
    x += adv;
    draw_big_dash(x, y, CS, cc, ox);
    x += adv;
  } else {
    if (h >= 10) dig5(x, y, h / 10, CS, cc, ox);
    x += adv;
    dig5(x, y, h % 10, CS, cc, ox);
    x += adv;
  }

  fill(x + 1, y + 3, 2, 2, colon_c, ox);
  fill(x + 1, y + 9, 2, 2, colon_c, ox);
  x += colon_w;

  if (!ok) {
    draw_big_dash(x, y, CS, cc, ox);
    x += adv;
    draw_big_dash(x, y, CS, cc, ox);
  } else {
    dig5(x, y, m / 10, CS, cc, ox);
    x += adv;
    dig5(x, y, m % 10, CS, cc, ox);
  }

  // Thin second sweep (no track fill) — sits between digits and meta row
  const int bx = 10, bw = W - 20, by = 18;
  if (ok) {
    int filled = (sec * bw + 30) / 60;
    if (filled < 1 && sec > 0) filled = 1;
    if (filled > 0) fill(bx, by, filled, 2, bar_fg, ox);
  }

  // Meta under the sweep so it never collides with HH:MM
  static const char *kDow[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
  if (ok) {
    int wi = s->wday;
    if (wi < 0 || wi > 6) wi = 0;
    text_at(2, 21, kDow[wi], mute, 1, ox);
    if (s->use_12h) text_at(W - 14, 21, (s->hour >= 12) ? "PM" : "AM", mute, 1, ox);
  }

  page_dots(PAGE_CLOCK, ox);
}

// News marquee: lock one headline per visit, scroll it once, then leave.
static constexpr int NEWS_PX_MS = 40;  // was 65 — faster ticker
static constexpr int NEWS_GAP_PX = 24;
static char s_news_lock[96];
static int s_news_cycle = 1;
static int s_news_rr = 0;

static void news_lock_for_visit(void) {
  static const char *kFallback = "News";
  const char *src = kFallback;
  int n = news_latest_count();
  if (n > 0) {
    if (s_news_rr >= n) s_news_rr = 0;
    const char *t = news_latest_title(s_news_rr);
    s_news_rr = (s_news_rr + 1) % n;
    if (t && t[0]) src = t;
  }
  strncpy(s_news_lock, src, sizeof(s_news_lock) - 1);
  s_news_lock[sizeof(s_news_lock) - 1] = 0;
  // Crawl from off-screen right → fully off left (+ small trail gap).
  s_news_cycle = W + text_px(s_news_lock, 1) + NEWS_GAP_PX;
  if (s_news_cycle < 1) s_news_cycle = 1;
}

static uint32_t news_dwell_ms(void) {
  uint32_t ms = (uint32_t)s_news_cycle * (uint32_t)NEWS_PX_MS;
  if (ms < 4000) ms = 4000;
  return ms;
}

static void draw_pine(int cx, int base_y, int hgt, uint16_t canopy, uint16_t trunk, int ox) {
  // Tiny fir: stacked triangles + 1px trunk. hgt is tip→base.
  if (hgt < 4) hgt = 4;
  for (int y = 0; y < hgt - 1; ++y) {
    int half = 1 + (y * 2) / (hgt - 1);  // widens toward base
    hline(cx - half, base_y - hgt + y, half * 2 + 1, canopy, ox);
  }
  vline(cx, base_y - 1, 1, trunk, ox);
}

static void draw_page_news(const home_state_t *s, int ox, uint32_t now) {
  // Local headline ticker — forest header + crawl
  uint16_t ink = rgb(220, 235, 200);       // pale leaf
  uint16_t moss = rgb(70, 120, 55);
  uint16_t canopy = rgb(40, 90, 45);
  uint16_t deep = rgb(8, 18, 10);
  uint16_t trunk = rgb(90, 60, 35);
  fill(0, 0, W, 11, deep, ox);
  // Ground mist line under canopy
  hline(0, 10, W, moss, ox);
  // Sparse pine row behind the label
  draw_pine(4, 10, 8, canopy, trunk, ox);
  draw_pine(11, 10, 6, moss, trunk, ox);
  draw_pine(54, 10, 7, canopy, trunk, ox);
  draw_pine(60, 10, 9, moss, trunk, ox);

  uint16_t halo = rgb(0, 0, 0);
  auto text_halo = [&](int x, int y, const char *t, uint16_t c) {
    text_at(x - 1, y, t, halo, 1, ox);
    text_at(x + 1, y, t, halo, 1, ox);
    text_at(x, y - 1, t, halo, 1, ox);
    text_at(x, y + 1, t, halo, 1, ox);
    text_at(x, y, t, c, 1, ox);
  };
  fill(18, 1, 28, 7, rgb(16, 36, 18), ox);
  text_halo(20, 1, "NEWS", ink);
  if (!s_news_lock[0]) news_lock_for_visit();
  const char *title = s_news_lock;

  int scroll = 0;
  if (s_cur_id == PAGE_NEWS) {
    // Wraps so a held page keeps crawling; unheld dwell is exactly one cycle, so the
    // slide-out starts right at the wrap. Keep the text off-screen while sliding.
    scroll = s_anim ? s_news_cycle
                    : (int)(((now - s_page_ms) / (uint32_t)NEWS_PX_MS) % (uint32_t)s_news_cycle);
  }
  text_at(W - scroll, 14, title, ink, 1, ox);
  fill(0, 12, 2, 12, rgb(0, 0, 0), ox);
  fill(W - 2, 12, 2, 12, rgb(0, 0, 0), ox);
  page_dots(PAGE_NEWS, ox);
}

// Compact % — two dots + thin slash (reads cleaner than the old 2×2 blobs)
static void draw_pct(int x, int y, uint16_t c, int ox) {
  fill(x, y, 2, 2, c, ox);
  px(x + 4, y + 2, c, ox);
  px(x + 3, y + 3, c, ox);
  px(x + 2, y + 4, c, ox);
  px(x + 1, y + 5, c, ox);
  fill(x + 3, y + 6, 2, 2, c, ox);
}

static void draw_page_indoor(const home_state_t *s, int ox) {
  // Chunky custom digits — centered block: icon | gap | value | unit
  // Temp row and humidity row get a clear vertical gap (was butt-joined at y=15).
  const int IS = 2;
  const int PCT_W = 5;
  const int y_temp = 0;
  const int y_rh = 16;  // 14px glyphs + 2px air
  uint16_t ic = s->in_valid ? rgb(255, 180, 125) : rgb(230, 190, 150);
  uint16_t hc = s->in_valid ? rgb(110, 195, 255) : rgb(150, 200, 240);

  const int icon_w = 9;
  const int gap = 3;
  int t = 0, rh = 0;
  int tw = 0, rhw = 0;
  if (s->in_valid) {
    t = clampi((int)lroundf(s->temp_in_c * 9.0f / 5.0f + 32.0f), -9, 99);
    rh = clampi((int)lroundf(s->rh_in), 0, 99);
    tw = big_w(t, IS) + 1 + 3;          // digits + gap + °
    rhw = big_w(rh, IS) + 2 + PCT_W;    // digits + gap + %
  } else {
    tw = 2 * (5 * IS) + 1 + 2 + 3;
    rhw = 2 * (5 * IS) + 1 + 2 + PCT_W;
  }
  int content_w = icon_w + gap + (tw > rhw ? tw : rhw);
  int x0 = (W - content_w) / 2;
  int x = x0 + icon_w + gap;

  icon_house(x0, y_temp + 1, ic, ox);
  icon_drop(x0 + 1, y_rh + 1, hc, ox);

  if (s->in_valid) {
    int used = draw_big_num(x, y_temp, t, IS, ic, ox);
    fill(x + used + 1, y_temp + 1, 3, 3, ic, ox);

    used = draw_big_num(x, y_rh, rh, IS, hc, ox);
    draw_pct(x + used + 2, y_rh + 2, hc, ox);
  } else {
    int bar_w = 2 * (5 * IS) + 1;
    int h = 4;
    fill(x, y_temp + (14 - h) / 2, bar_w, h, ic, ox);
    fill(x + bar_w + 2, y_temp + 1, 3, 3, ic, ox);

    fill(x, y_rh + (14 - h) / 2, bar_w, h, hc, ox);
    draw_pct(x + bar_w + 2, y_rh + 2, hc, ox);
  }
  page_dots(PAGE_IN, ox);
}

// Weather-reaction moods for the idle buddy page.
enum {
  REACT_COMFY = 0,
  REACT_HOT,
  REACT_COLD,
  REACT_CLOUD,
  REACT_RAIN,
  REACT_SNOW,
  REACT_STORM,
  REACT_FOG,
  REACT_WIND,  // blown away
  REACT_AQI,   // bad air → mask
};

#ifndef HEY_HOME_WIND_KMH
#define HEY_HOME_WIND_KMH 45.0f  // ~28 mph — strong breeze+
#endif
#ifndef HEY_HOME_AQI_BAD
#define HEY_HOME_AQI_BAD 100  // US AQI unhealthy-for-sensitive+
#endif

static int buddy_react(const home_state_t *s) {
  int f = 70;
  if (s->wx_valid) f = (int)lroundf(s->temp_out_c * 9.0f / 5.0f + 32.0f);
  if (!s->wx_valid) return REACT_COMFY;
  // Precip / storm win; then wind; then bad air; else comfort from sky+temp.
  if (s->wx_code == WX_STORM) return REACT_STORM;
  if (s->wx_code == WX_RAIN) return REACT_RAIN;
  if (s->wx_code == WX_SNOW) return REACT_SNOW;
  if (s->wind_kmh >= HEY_HOME_WIND_KMH) return REACT_WIND;
  if (s->aqi_valid && s->us_aqi >= HEY_HOME_AQI_BAD) return REACT_AQI;
  if (s->wx_code == WX_FOG) return REACT_FOG;
  if (s->wx_code == WX_CLOUD) {
    if (f <= 40) return REACT_COLD;
    if (f >= 88) return REACT_HOT;
    return REACT_CLOUD;
  }
  if (f <= 40) return REACT_COLD;
  if (f >= 88) return REACT_HOT;
  return REACT_COMFY;
}

static void disc(int cx, int cy, int r, uint16_t c, int ox) {
  int r2 = r * r;
  for (int dy = -r; dy <= r; ++dy)
    for (int dx = -r; dx <= r; ++dx)
      if (dx * dx + dy * dy <= r2) px(cx + dx, cy + dy, c, ox);
}

static void buddy_smile(int cx, int cy, uint16_t eye, int ox) {
  hline(cx - 3, cy + 5, 7, eye, ox);
  px(cx - 3, cy + 4, eye, ox);
  px(cx + 3, cy + 4, eye, ox);
}

static void buddy_rain_fall(uint32_t now, uint16_t rain, int ox) {
  for (int i = 0; i < 6; ++i) {
    int ph = (int)((now / 140 + i * 3) % 10);
    vline(4 + i * 10, 1 + ph, 2, rain, ox);
  }
}

static int s_buddy_var = 0;

static void buddy_pick_skit(void) { s_buddy_var = (int)(esp_random() % 3); }

static void draw_page_buddy(const home_state_t *s, int ox, uint32_t now) {
  const int react = buddy_react(s);
  const int var = s_buddy_var;  // locked for the 15 s visit; re-rolled on arrival
  const int phase = (int)((now / 70) % 16);
  int bob = (phase < 8) ? 0 : 1;
  int shiver = 0;
  int blow = 0;
  int sway = 0;
  if (react == REACT_COLD && var == 0) {
    // Micro-tremor, not a left/right slide. Irregular ±1 with a vertical jitter.
    static const int8_t kSh[] = {0, 1, 0, -1, 1, 0, -1, 0, 1, -1, 0, 1, 0, -1, 1, -1,
                                 0, 0, 1, -1, 0, 1, 0, -1, 1, 1, -1, 0, -1, 0, 1, 0};
    int t = (int)(now / 55);
    shiver = kSh[t & 31];
    bob = 1 + (kSh[(t * 3 + 7) & 31] > 0 ? 1 : 0);
  } else if (react == REACT_COLD && var == 2) {
    bob = (phase % 6 < 3) ? 0 : 2;  // hop to keep warm
  } else if (react == REACT_SNOW) {
    bob = (phase % 6 < 3) ? 0 : 2;
  } else if (react == REACT_STORM && var == 0) {
    bob = (phase % 5 == 0) ? -1 : 0;
  } else if (react == REACT_STORM && var == 2) {
    bob = 3;  // ducked
  } else if (react == REACT_HOT && var == 2) {
    bob = 2 + ((phase / 4) & 1);  // melting
  } else if (react == REACT_HOT) {
    bob = (phase / 4) & 1;
  } else if (react == REACT_WIND && var == 0) {
    int cycle = (int)((now / 80) % 40);
    if (cycle < 10) {
      blow = cycle;
      bob = (cycle & 1);
    } else if (cycle < 28) {
      blow = 10 + (cycle - 10) * 3;
      bob = 1 + ((cycle & 2) ? 1 : 0);
    } else {
      blow = -20 + (cycle - 28) * 2;
      bob = 1;
    }
  } else if (react == REACT_WIND) {
    blow = 2;  // leaning into the gale
    sway = ((now / 90) & 1);
  } else if (react == REACT_RAIN && var == 2) {
    bob = (phase % 8 < 4) ? 0 : 3;  // puddle jump
  } else if (react == REACT_FOG && var == 2) {
    sway = wx_drift(now, 2400, 4);  // lost, wandering
  } else if (react == REACT_COMFY && var == 1) {
    sway = wx_drift(now, 1600, 2);
  } else if (react == REACT_COMFY && var == 2) {
    bob = (phase % 6 < 3) ? 0 : 2;
  } else if (react == REACT_AQI && var == 1) {
    bob = ((now / 180) % 5 == 0) ? 2 : 0;  // cough jerk
  }

  const int cx = 32 + shiver + blow + sway, cy = 14 + bob;
  const uint16_t face = (react == REACT_COLD) ? rgb(230, 235, 245) : rgb(255, 220, 160);
  const uint16_t face_d = (react == REACT_COLD) ? rgb(190, 200, 220) : rgb(230, 175, 110);
  const uint16_t eye = rgb(20, 18, 30);
  const uint16_t cheek =
      (react == REACT_COLD) ? rgb(160, 190, 230) : rgb(255, 150, 130);
  const uint16_t arm = (react == REACT_COLD) ? rgb(200, 210, 230) : rgb(230, 175, 110);

  fill(cx - 10, cy + 11, 20, 2, rgb(0, 0, 0), ox);
  if (react == REACT_COLD && var == 0 && shiver != 0)
    disc(cx - shiver * 2, cy, 11, rgb(40, 55, 80), ox);
  disc(cx, cy, 11, face, ox);
  fill(cx - 8, cy + 2, 3, 2, cheek, ox);
  fill(cx + 6, cy + 2, 3, 2, cheek, ox);
  hline(cx - 5, cy + 8, 11, face_d, ox);

  int ex = 0, ey = 0;
  bool blink = (phase == 0);
  bool hide_eyes = false;
  if (react == REACT_HOT) ey = 1;
  else if (react == REACT_COLD) ey = 1;
  else if (react == REACT_STORM) ey = -1;
  else if (react == REACT_FOG) ex = ((now / 350) & 1) ? 1 : -1;
  else if (react == REACT_SNOW) ey = (var == 1) ? 1 : -1;
  else if (react == REACT_RAIN) ey = (var == 1) ? -1 : 1;
  else if (react == REACT_WIND) {
    ex = 1;
    ey = -1;
  } else if (react == REACT_AQI) ey = 1;
  else if (react == REACT_CLOUD && var == 1) ey = -1;
  if (react == REACT_STORM && var == 1 && ((now / 700) % 3) != 0) hide_eyes = true;

  if (hide_eyes) {
    fill(cx - 7, cy - 3, 6, 4, arm, ox);
    fill(cx + 2, cy - 3, 6, 4, arm, ox);
  } else if (blink && react != REACT_STORM && react != REACT_AQI &&
             !(react == REACT_COMFY && var == 1)) {
    hline(cx - 5, cy - 1, 3, eye, ox);
    hline(cx + 3, cy - 1, 3, eye, ox);
  } else if (react == REACT_COMFY && var == 1) {
    // Wink
    fill(cx - 5, cy - 2, 3, 3, eye, ox);
    px(cx - 4, cy - 2, rgb(255, 255, 255), ox);
    hline(cx + 3, cy - 1, 3, eye, ox);
  } else if (react == REACT_STORM && !hide_eyes) {
    fill(cx - 6 + ex, cy - 3 + ey, 4, 4, eye, ox);
    fill(cx + 3 + ex, cy - 3 + ey, 4, 4, eye, ox);
    px(cx - 5 + ex, cy - 3 + ey, rgb(255, 255, 255), ox);
    px(cx + 4 + ex, cy - 3 + ey, rgb(255, 255, 255), ox);
  } else {
    fill(cx - 5 + ex, cy - 2 + ey, 3, 3, eye, ox);
    fill(cx + 3 + ex, cy - 2 + ey, 3, 3, eye, ox);
    px(cx - 4 + ex, cy - 2 + ey, rgb(255, 255, 255), ox);
    px(cx + 4 + ex, cy - 2 + ey, rgb(255, 255, 255), ox);
  }

  switch (react) {
    case REACT_HOT: {
      uint16_t sweat = rgb(120, 200, 255);
      if (var == 1) {
        // Fan + tongue
        fill(cx - 1, cy + 4, 3, 3, eye, ox);
        px(cx, cy + 6, rgb(255, 90, 110), ox);
        int wave = ((now / 100) & 1) ? 1 : 0;
        fill(cx + 10, cy + 1 + wave, 3, 5, arm, ox);
        hline(cx + 12, cy + wave, 4, rgb(255, 230, 140), ox);
      } else if (var == 2) {
        fill(cx - 2, cy + 5, 5, 3, eye, ox);
        for (int i = 0; i < 3; ++i) {
          int ph = (int)((now / 200 + i * 4) % 7);
          px(cx - 6 + i * 6, cy + 10 + ph / 2, sweat, ox);
        }
      } else {
        fill(cx - 2, cy + 4, 5, 4, eye, ox);
        fill(cx - 1, cy + 5, 3, 2, rgb(40, 20, 30), ox);
        for (int i = 0; i < 3; ++i) {
          int ph = (int)((now / 160 + i * 5) % 8);
          px(cx + 9 + (i & 1), cy - 2 + ph, sweat, ox);
          if (ph < 7) px(cx + 9 + (i & 1), cy - 1 + ph, sweat, ox);
        }
      }
      break;
    }
    case REACT_COLD: {
      uint16_t puff = rgb(200, 220, 240);
      if (var == 1) {
        // Hands at mouth, blowing
        hline(cx - 2, cy + 5, 5, eye, ox);
        fill(cx - 4, cy + 4, 3, 3, arm, ox);
        fill(cx + 2, cy + 4, 3, 3, arm, ox);
        int ph = (int)((now / 100) % 10);
        disc(cx + ph / 2, cy + 3 - ph / 5, 1 + (ph > 5), puff, ox);
      } else if (var == 2) {
        hline(cx - 3, cy + 5, 7, eye, ox);
        fill(cx - 12, cy - 2, 3, 5, rgb(80, 140, 220), ox);
        fill(cx + 10, cy - 2, 3, 5, rgb(80, 140, 220), ox);
      } else {
        hline(cx - 3, cy + 5, 7, eye, ox);
        if ((now / 80) & 1) {
          for (int i = 0; i < 3; ++i) px(cx - 2 + i * 2, cy + 6, eye, ox);
        }
        hline(cx - 10, cy + 9, 8, arm, ox);
        hline(cx + 3, cy + 9, 8, arm, ox);
        fill(cx - 3, cy + 8, 7, 3, arm, ox);
        int ph = (int)((now / 120) % 8);
        disc(cx + 11 + ph / 3, cy + 1 - ph / 4, 1 + (ph > 4), puff, ox);
      }
      break;
    }
    case REACT_RAIN: {
      uint16_t rain = rgb(80, 160, 255);
      if (var == 1) {
        buddy_smile(cx, cy, eye, ox);
        uint16_t umb = rgb(255, 90, 90);
        hline(cx - 9, cy - 13, 19, umb, ox);
        hline(cx - 8, cy - 12, 17, umb, ox);
        px(cx - 10, cy - 12, umb, ox);
        px(cx + 10, cy - 12, umb, ox);
        vline(cx + 8, cy - 11, 6, rgb(180, 180, 190), ox);
        buddy_rain_fall(now, rain, ox);
      } else if (var == 2) {
        buddy_smile(cx, cy, eye, ox);
        hline(cx - 8, cy + 12, 17, rgb(40, 80, 140), ox);
        if (bob == 0) {
          px(cx - 10, cy + 11, rain, ox);
          px(cx + 11, cy + 11, rain, ox);
        }
        buddy_rain_fall(now, rain, ox);
      } else {
        hline(cx - 3, cy + 5, 7, eye, ox);
        px(cx - 3, cy + 6, eye, ox);
        px(cx + 3, cy + 6, eye, ox);
        buddy_rain_fall(now, rain, ox);
      }
      break;
    }
    case REACT_SNOW: {
      uint16_t flake = rgb(255, 255, 255);
      for (int i = 0; i < 5; ++i) {
        int ph = (int)((now / 220 + i * 7) % 12);
        px(6 + i * 12 + ((ph & 1) ? 1 : 0), 1 + ph, flake, ox);
      }
      if (var == 1) {
        // Tongue out, flake lands on it
        hline(cx - 3, cy + 4, 7, eye, ox);
        fill(cx - 1, cy + 5, 3, 3, rgb(255, 90, 110), ox);
        px(cx, cy + 4, flake, ox);
      } else if (var == 2) {
        buddy_smile(cx, cy, eye, ox);
        int throw_p = (int)((now / 80) % 16);
        int bx = cx + 10 + throw_p;
        int by = cy + 2 - (throw_p < 8 ? throw_p / 2 : (16 - throw_p) / 2);
        disc(bx, by, 1, flake, ox);
        fill(cx + 9, cy + 3, 3, 3, arm, ox);
      } else {
        hline(cx - 4, cy + 5, 9, eye, ox);
        px(cx - 4, cy + 4, eye, ox);
        px(cx + 4, cy + 4, eye, ox);
        px(cx + 12, cy + 4, flake, ox);
        px(cx + 13, cy + 3, flake, ox);
      }
      break;
    }
    case REACT_STORM: {
      uint16_t bolt = rgb(255, 230, 80);
      bool flash = (phase % 6) < 3;
      if (var == 1) {
        hline(cx - 2, cy + 5, 5, eye, ox);
        if (flash) {
          px(cx + 16, cy - 8, bolt, ox);
          px(cx + 15, cy - 7, bolt, ox);
          hline(cx + 14, cy - 6, 3, bolt, ox);
          px(cx + 15, cy - 5, bolt, ox);
        }
      } else if (var == 2) {
        rect(cx - 2, cy + 4, 5, 3, eye, ox);
        if (flash) hline(0, 0, W, bolt, ox);
      } else {
        rect(cx - 2, cy + 4, 5, 4, eye, ox);
        if (flash) {
          px(cx - 16, cy - 6, bolt, ox);
          px(cx - 17, cy - 5, bolt, ox);
          px(cx - 18, cy - 4, bolt, ox);
          hline(cx - 18, cy - 4, 3, bolt, ox);
          px(cx - 17, cy - 3, bolt, ox);
        }
      }
      break;
    }
    case REACT_FOG: {
      uint16_t mist = rgb(160, 165, 175);
      for (int i = 0; i < 3; ++i) {
        int dx = wx_drift(now + (uint32_t)i * 600, 3800, 3);
        hline(2 + dx, 4 + i * 4, 14, mist, ox);
        hline(48 + dx, 6 + i * 4, 12, mist, ox);
      }
      if (var == 1) {
        hline(cx - 2, cy + 5, 5, eye, ox);
        int wave = ((now / 120) & 1) ? 0 : 1;
        fill(cx + 10, cy - 1 + wave, 3, 4, arm, ox);
      } else if (var == 2) {
        rect(cx - 1, cy + 4, 3, 3, eye, ox);  // "where am I"
      } else {
        hline(cx - 2, cy + 5, 5, eye, ox);
      }
      break;
    }
    case REACT_WIND: {
      uint16_t gust = rgb(180, 200, 220);
      for (int i = 0; i < 5; ++i) {
        int ph = (int)((now / 90 + i * 3) % 8);
        hline(2 + i * 5 - ph, 3 + (i % 3) * 5, 4 + (ph & 1), gust, ox);
      }
      fill(cx - 2, cy + 4, 5, 3, eye, ox);
      if (var == 1) {
        // Hair / cheeks stretched downwind
        hline(cx + 8, cy - 6, 5, face, ox);
        px(cx + 13, cy - 5, face, ox);
      } else if (var == 2) {
        uint16_t hat = rgb(220, 70, 70);
        int fly = (int)((now / 70) % 24);
        if (fly < 8) {
          hline(cx - 6, cy - 12, 13, hat, ox);
          fill(cx - 4, cy - 14, 9, 2, hat, ox);
        } else {
          int hx = cx + 4 + (fly - 8) * 2;
          hline(hx, cy - 12 - (fly - 8) / 3, 8, hat, ox);
        }
      }
      break;
    }
    case REACT_AQI: {
      uint16_t haze = rgb(160, 130, 60);
      for (int i = 0; i < 4; ++i) {
        int ph = (int)((now / 300 + i * 5) % 10);
        px(4 + i * 16, 2 + ph, haze, ox);
      }
      if (var == 1) {
        // Cough, no mask
        fill(cx - 2, cy + 4, 5, 3, eye, ox);
        int puff = (int)((now / 180) % 6);
        disc(cx + 10 + puff, cy + 4, 1, haze, ox);
      } else if (var == 2) {
        buddy_smile(cx, cy, eye, ox);
        int wave = ((now / 110) & 1) ? 0 : 1;
        fill(cx + 11, cy + wave, 3, 5, arm, ox);
      } else {
        hline(cx - 3, cy + 6, 7, eye, ox);
        uint16_t mask = rgb(210, 220, 230);
        uint16_t strap = rgb(90, 100, 110);
        fill(cx - 7, cy + 2, 15, 6, mask, ox);
        hline(cx - 9, cy + 3, 2, strap, ox);
        hline(cx + 8, cy + 3, 2, strap, ox);
        fill(cx - 5 + ex, cy - 2 + ey, 3, 3, eye, ox);
        fill(cx + 3 + ex, cy - 2 + ey, 3, 3, eye, ox);
      }
      break;
    }
    case REACT_CLOUD: {
      if (var == 1) {
        hline(cx - 2, cy + 5, 5, eye, ox);
        int dx = wx_drift(now, 3000, 6);
        draw_wx_icon_sm(24 + dx, 0, WX_CLOUD, true, ox, now, 0);
      } else if (var == 2) {
        // Yawn
        int open = ((now / 250) % 8) < 4;
        if (open) {
          fill(cx - 2, cy + 4, 5, 4, eye, ox);
          fill(cx - 1, cy + 5, 3, 2, rgb(40, 20, 30), ox);
        } else {
          hline(cx - 2, cy + 5, 5, eye, ox);
        }
        draw_wx_icon_sm(2, 2, WX_CLOUD, true, ox, now, 0);
      } else {
        buddy_smile(cx, cy, eye, ox);
        draw_wx_icon_sm(2, 2, WX_CLOUD, true, ox, now, 0);
      }
      break;
    }
    case REACT_COMFY:
    default: {
      if (var == 1) {
        buddy_smile(cx, cy, eye, ox);
        draw_wx_icon_sm(50, 1, WX_CLEAR, true, ox, now, 0);
      } else if (var == 2) {
        buddy_smile(cx, cy, eye, ox);
        int wave = ((now / 120) & 1) ? 0 : 2;
        fill(cx + 11, cy + 2 - wave, 3, 4, arm, ox);
        draw_wx_icon_sm(2, 1, WX_CLEAR, true, ox, now, 0);
      } else {
        buddy_smile(cx, cy, eye, ox);
        draw_wx_icon_sm(50, 1, WX_CLEAR, true, ox, now, 0);
      }
      break;
    }
  }

  if (s->wx_valid) {
    int f = (int)lroundf(s->temp_out_c * 9.0f / 5.0f + 32.0f);
    char t[6];
    snprintf(t, sizeof(t), "%d", f);
    text_at(1, 22, t, temp_color(f), 1, ox);
  }
  page_dots(PAGE_BUDDY, ox);
}

static int c_to_f(float c) { return (int)lroundf(c * 9.0f / 5.0f + 32.0f); }

// Continuous °F ramp for the hourly line; temp_color()'s bands are too coarse
// to show a 12 h swing.
static uint16_t temp_grad(float f) {
  static const struct { float f; uint8_t r, g, b; } k[] = {
      {10, 90, 140, 255},  {32, 150, 195, 255}, {50, 240, 245, 255},
      {65, 255, 240, 170}, {80, 255, 190, 80},  {95, 255, 100, 60},
  };
  const int n = sizeof k / sizeof k[0];
  if (f <= k[0].f) return rgb(k[0].r, k[0].g, k[0].b);
  for (int i = 1; i < n; ++i) {
    if (f > k[i].f) continue;
    float t = (f - k[i - 1].f) / (k[i].f - k[i - 1].f);
    return rgb(k[i - 1].r + (k[i].r - k[i - 1].r) * t, k[i - 1].g + (k[i].g - k[i - 1].g) * t,
               k[i - 1].b + (k[i].b - k[i - 1].b) * t);
  }
  return rgb(k[n - 1].r, k[n - 1].g, k[n - 1].b);
}

// Bresenham line, colour interpolated from fa at (x0,y0) to fb at (x1,y1).
static void grad_line(int x0, int y0, float fa, int x1, int y1, float fb, int ox) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy, n = dx > -dy ? dx : -dy, k = 0;
  for (;;) {
    px(x0, y0, temp_grad(n ? fa + (fb - fa) * k++ / n : fb), ox);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) {
      err += dy;
      x0 += sx;
    }
    if (e2 <= dx) {
      err += dx;
      y0 += sy;
    }
  }
}

static void draw_page_hourly(const home_state_t *s, int ox) {
  // 12 columns × 5px: auto-scaled temp line (lo..hi), coloured by °F at each
  // pixel. now/+11h temps up top.
  const int CW = 5, x0 = (W - HEY_HOME_HR_N * CW) / 2;
  const int top = 8, bot = 27;
  text_at((W - text_px("12H", 1)) / 2, 0, "12H", rgb(120, 120, 135), 1, ox);
  if (!s->hr_valid) {
    fill(x0, 13, HEY_HOME_HR_N * CW, 2, rgb(70, 70, 80), ox);
    page_dots(PAGE_HOURLY, ox);
    return;
  }
  int f[HEY_HOME_HR_N];
  int lo = 999, hi = -999;
  for (int i = 0; i < HEY_HOME_HR_N; ++i) {
    f[i] = c_to_f(s->hr_temp_c[i]);
    if (f[i] < lo) lo = f[i];
    if (f[i] > hi) hi = f[i];
  }
  int span = hi - lo > 0 ? hi - lo : 1;

  int px0 = 0, py0 = 0;
  for (int i = 0; i < HEY_HOME_HR_N; ++i) {
    int x = x0 + i * CW + 2;
    int y = bot - (f[i] - lo) * (bot - top) / span;
    if (i > 0) grad_line(px0, py0, f[i - 1], x, y, f[i], ox);
    else px(x, y, temp_grad(f[i]), ox);
    px0 = x;
    py0 = y;
  }
  const int end = f[HEY_HOME_HR_N - 1];
  draw_tiny_num(1, 0, f[0], temp_grad(f[0]), ox);
  draw_tiny_num(W - 9, 0, end, temp_grad(end), ox);
  page_dots(PAGE_HOURLY, ox);
}

static int tiny_hm_w(int mins, bool h12) {
  int h = mins / 60;
  if (h12) {
    h %= 12;
    if (h == 0) h = 12;
  }
  return h >= 10 ? 17 : 13;
}

static void draw_tiny_hm(int x, int y, int mins, bool h12, uint16_t c, int ox) {
  int h = mins / 60, m = mins % 60;
  if (h12) {
    h %= 12;
    if (h == 0) h = 12;
  }
  if (h >= 10) {
    dig3(x, y, h / 10, c, ox);
    x += 4;
  }
  dig3(x, y, h % 10, c, ox);
  x += 4;
  px(x, y + 1, c, ox);
  px(x, y + 3, c, ox);
  x += 2;
  dig3(x, y, m / 10, c, ox);
  dig3(x + 4, y, m % 10, c, ox);
}

// Days since the 2000-01-06 18:14 UTC new moon, mod one synodic month.
static constexpr double kSyn = 29.530588853;
static double moon_age(time_t epoch) {
  double age = fmod((double)(epoch - 947182440) / 86400.0, kSyn);
  return age < 0 ? age + kSyn : age;
}

static void draw_moon_disc(int cx, int cy, int R, double phase, uint16_t lit, uint16_t dark,
                           int ox) {
  float k = cosf(2.0f * (float)M_PI * (float)phase);
  bool waxing = phase < 0.5;
  for (int dy = -R; dy <= R; ++dy) {
    float w = sqrtf((float)(R * R - dy * dy));
    float xt = w * k;
    for (int dx = -R; dx <= R; ++dx) {
      if (dx * dx + dy * dy > R * R) continue;
      bool on = waxing ? ((float)dx > xt) : ((float)dx < -xt);
      px(cx + dx, cy + dy, on ? lit : dark, ox);
    }
  }
}

// Geocentric lunar altitude: leading Meeus ch.47 terms. Rise/set within ~2 min of USNO.
static double moon_alt_deg(double epoch, double lat, double lon) {
  const double rad = M_PI / 180.0, e = rad * 23.4397;
  double d = epoch / 86400.0 - 10957.5;  // days since J2000.0
  double L = rad * (218.316 + 13.176396 * d);
  double M = rad * (134.963 + 13.064993 * d);
  double F = rad * (93.272 + 13.229350 * d);
  double D = rad * (297.850 + 12.190749 * d);
  double Ms = rad * (357.529 + 0.985600 * d);
  double l = L + rad * (6.289 * sin(M) + 1.274 * sin(2 * D - M) + 0.658 * sin(2 * D) +
                        0.214 * sin(2 * M) - 0.186 * sin(Ms) - 0.114 * sin(2 * F));
  double b = rad * (5.128 * sin(F) + 0.281 * sin(M + F) + 0.278 * sin(M - F) +
                    0.173 * sin(2 * D - F));
  double ra = atan2(sin(l) * cos(e) - tan(b) * sin(e), cos(l));
  double dec = asin(sin(b) * cos(e) + cos(b) * sin(e) * sin(l));
  double H = rad * (280.16 + 360.9856235 * d + lon) - ra;
  double phi = rad * lat;
  return asin(sin(phi) * sin(dec) + cos(phi) * cos(dec) * cos(H)) / rad;
}

// Current pass if the moon is up (last rise, next set), else the next one. 0 = not found.
static bool moon_pass(time_t now, double lat, double lon, time_t *rise, time_t *set) {
  const double h0 = 0.125;  // parallax − refraction − semidiameter, geocentric
  const int step = 1800;
  bool up = moon_alt_deg((double)now, lat, lon) >= h0;
  time_t r_prev = 0, r_next = 0, s_next = 0, s_after = 0;
  time_t t = now - 18 * 3600;  // moon is never up longer than ~16.5h at mid-latitudes
  double a0 = moon_alt_deg((double)t, lat, lon) - h0;
  for (; t < now + 48 * 3600; t += step) {
    double a1 = moon_alt_deg((double)(t + step), lat, lon) - h0;
    if ((a0 < 0) != (a1 < 0)) {
      time_t te = t + (time_t)(step * a0 / (a0 - a1));
      if (a1 >= 0) {
        if (te <= now) r_prev = te;
        else if (!r_next) r_next = te;
      } else if (te > now) {
        if (!s_next) s_next = te;
        if (r_next && !s_after) s_after = te;
      }
    }
    a0 = a1;
    if (up ? s_next != 0 : s_after != 0) break;
  }
  *rise = up ? r_prev : r_next;
  *set = up ? s_next : s_after;
  return up;
}

static int local_min(time_t t) {
  struct tm tm;
  localtime_r(&t, &tm);
  return tm.tm_hour * 60 + tm.tm_min;
}

// Night half of the sun page while the moon is up: its arc, moonrise / moonset, phase disc.
// Returns false (draws nothing) when the moon is down so the caller shows the sun page.
static bool draw_moon_arc(const home_state_t *s, int ox) {
  const int cx = 32, hy = 22, R = 18;
  time_t t = time(nullptr);
  static time_t c_key = -1, c_rise = 0, c_set = 0;
  static bool c_up = false;
  if (t >= 1700000000 && t / 600 != c_key) {
    c_key = t / 600;
    c_up = moon_pass(t, s->home_lat, s->home_lon, &c_rise, &c_set);
  }
  if (c_key < 0 || !c_up || !c_rise || c_set <= c_rise || t >= c_set) return false;
  float frac = (float)(t - c_rise) / (float)(c_set - c_rise);

  for (int a = 0; a <= 180; a += 4) {
    float r = (float)a * (float)M_PI / 180.0f;
    int x = cx - (int)lroundf(R * cosf(r));
    int y = hy - (int)lroundf(R * sinf(r));
    px(x, y, (float)a / 180.0f <= frac ? rgb(95, 105, 140) : rgb(28, 30, 45), ox);
  }
  float r = frac * (float)M_PI;
  draw_moon_disc(cx - (int)lroundf(R * cosf(r)), hy - (int)lroundf(R * sinf(r)), 4,
                 moon_age(t) / kSyn, rgb(235, 230, 200), rgb(30, 30, 40), ox);

  draw_tiny_hm(2, 25, local_min(c_rise), s->use_12h, rgb(210, 215, 235), ox);
  int m = local_min(c_set);
  draw_tiny_hm(W - 2 - tiny_hm_w(m, s->use_12h), 25, m, s->use_12h, rgb(140, 150, 190), ox);
  return true;
}

static void draw_page_sun(const home_state_t *s, int ox, uint32_t now) {
  // Daylight arc: sunrise on the left horizon, sunset on the right. Night with the moon up: its arc.
  const int cx = 32, hy = 22, R = 18;
  uint16_t horizon = rgb(70, 60, 45);
  hline(4, hy, W - 8, horizon, ox);
  bool ok = s->sun_valid && s->clock_valid && s->sun_set_min > s->sun_rise_min;
  int rise = s->sun_rise_min, set = s->sun_set_min;
  int t = s->hour * 60 + s->minute;
  bool day = ok && t >= rise && t < set;
  if (ok && !day && draw_moon_arc(s, ox)) {
    page_dots(PAGE_SUN, ox);
    return;
  }
  float frac = day ? (float)(t - rise) / (float)(set - rise) : 0.0f;

  for (int a = 0; a <= 180; a += 4) {
    float r = (float)a * (float)M_PI / 180.0f;
    int x = cx - (int)lroundf(R * cosf(r));
    int y = hy - (int)lroundf(R * sinf(r));
    bool done = day && (float)a / 180.0f <= frac;
    px(x, y, done ? rgb(140, 100, 30) : rgb(45, 38, 22), ox);
  }

  if (!ok) {
    fill(2, 26, 13, 2, rgb(70, 70, 80), ox);
    fill(W - 15, 26, 13, 2, rgb(70, 70, 80), ox);
    page_dots(PAGE_SUN, ox);
    return;
  }

  if (day) {
    float r = frac * (float)M_PI;
    int sx = cx - (int)lroundf(R * cosf(r));
    int sy = hy - (int)lroundf(R * sinf(r));
    uint16_t sun = rgb(255, 205, 50);
    icon_sun_core(sx, sy, 2, sun, ox);
    icon_sun_rays(sx, sy, 4, now, sun, ox);
  } else {
    // Below the horizon, travelling back right → left between the time labels.
    int night = 1440 - (set - rise);
    int into = (t - set + 1440) % 1440;
    float nf = night > 0 ? (float)into / (float)night : 0.0f;
    int mx = 44 - (int)lroundf(24.0f * nf);
    disc(mx, 26, 1, rgb(150, 160, 190), ox);
  }

  draw_tiny_hm(2, 25, rise, s->use_12h, rgb(255, 190, 90), ox);
  draw_tiny_hm(W - 2 - tiny_hm_w(set, s->use_12h), 25, set, s->use_12h, rgb(255, 120, 70), ox);
  page_dots(PAGE_SUN, ox);
}

static void draw_page_moon(const home_state_t *s, int ox) {
  (void)s;
  time_t epoch = time(nullptr);
  const int cx = 16, cy = 14, R = 10;
  if (epoch < 1700000000) {  // SNTP not synced yet
    disc(cx, cy, R, rgb(30, 30, 40), ox);
    page_dots(PAGE_MOON, ox);
    return;
  }
  double age = moon_age(epoch);
  double phase = age / kSyn;  // 0 new, 0.5 full
  static bool logged = false;
  if (!logged) {
    logged = true;
    HH_LOG("moon", "age=%.2f d phase=%.3f", age, phase);
  }

  bool waxing = phase < 0.5;
  uint16_t lit = rgb(235, 230, 200), dark = rgb(30, 30, 40);
  draw_moon_disc(cx, cy, R, phase, lit, dark, ox);

  int illum = (int)lround((1.0 - cos(2.0 * M_PI * phase)) * 50.0);
  if (illum > 99) illum = 99;
  int used = draw_big_num(32, 3, illum, 2, lit, ox);
  draw_pct(32 + used + 2, 5, lit, ox);
  const char *name = (age < 1.0 || age > kSyn - 1.0) ? "NEW"
                     : (fabs(age - kSyn / 2) < 1.0)   ? "FULL"
                     : waxing                         ? "WAX"
                                                      : "WANE";
  text_at(32, 20, name, rgb(150, 150, 170), 1, ox);
  page_dots(PAGE_MOON, ox);
}

static uint16_t aqi_color(int b) {
  static const uint8_t k[6][3] = {{0, 228, 0},     {255, 255, 0},  {255, 126, 0},
                                  {255, 0, 0},     {143, 63, 151}, {126, 0, 35}};
  return rgb(k[b][0], k[b][1], k[b][2]);
}

static int aqi_band(int aqi, int *lo, int *hi) {
  static const int edge[7] = {0, 51, 101, 151, 201, 301, 501};
  int b = 0;
  while (b < 5 && aqi >= edge[b + 1]) ++b;
  *lo = edge[b];
  *hi = edge[b + 1];
  return b;
}

static void draw_page_aqi(const home_state_t *s, int ox) {
  const int S = 2, adv = 5 * S + 1;
  const int bx = 2, by = 19, SW = 9;
  uint16_t label = rgb(150, 150, 170);
  if (!s->aqi_valid) {
    int x0 = (W - (2 * adv - 1 + 3 + text_px("AQI", 1))) / 2;
    draw_big_dash(x0, 1, S, label, ox);
    draw_big_dash(x0 + adv, 1, S, label, ox);
    text_at(x0 + 2 * adv + 2, 4, "AQI", label, 1, ox);
    for (int b = 0; b < 6; ++b) fill(bx + b * (SW + 1), by, SW, 2, rgb(40, 40, 48), ox);
    page_dots(PAGE_AQI, ox);
    return;
  }
  int aqi = clampi(s->us_aqi, 0, 500);
  int lo, hi;
  int band = aqi_band(aqi, &lo, &hi);
  uint16_t bc = aqi_color(band);

  char d[4];
  snprintf(d, sizeof(d), "%d", aqi);
  int n = (int)strlen(d);
  int nw = n * adv - 1;
  int x0 = (W - (nw + 3 + text_px("AQI", 1))) / 2;
  for (int i = 0; i < n; ++i) dig5(x0 + i * adv, 1, d[i] - '0', S, bc, ox);
  text_at(x0 + nw + 3, 4, "AQI", label, 1, ox);

  for (int b = 0; b < 6; ++b) {
    uint16_t c = (b == band) ? aqi_color(b) : rgb(40, 40, 48);
    fill(bx + b * (SW + 1), by, SW, 2, c, ox);
  }
  int mx = bx + band * (SW + 1) + (aqi - lo) * (SW - 1) / (hi - lo);
  vline(mx, by - 3, 2, rgb(255, 255, 255), ox);

  if (s->sun_valid) {
    int uv = (int)lroundf(s->uv_max);
    uint16_t uc = uv < 3    ? rgb(0, 228, 0)
                  : uv < 6  ? rgb(255, 255, 0)
                  : uv < 8  ? rgb(255, 126, 0)
                  : uv < 11 ? rgb(255, 0, 0)
                            : rgb(143, 63, 151);
    char t[8];
    snprintf(t, sizeof(t), "UV %d", uv);
    text_at((W - text_px(t, 1)) / 2, 22, t, uc, 1, ox);
  }
  page_dots(PAGE_AQI, ox);
}

// Alert marquee — same crawl as news, red header.
static char s_alert_lock[48];
static int s_alert_cycle = 1;

static void alert_lock_for_visit(const home_state_t *s) {
  strncpy(s_alert_lock, s->alert_event[0] ? s->alert_event : "Weather alert",
          sizeof(s_alert_lock) - 1);
  s_alert_lock[sizeof(s_alert_lock) - 1] = 0;
  s_alert_cycle = W + text_px(s_alert_lock, 1) + NEWS_GAP_PX;
}

static void draw_page_alert(const home_state_t *s, int ox, uint32_t now) {
  uint16_t ink = rgb(255, 230, 220);
  uint16_t hdr = ((now / 500) & 1) ? rgb(150, 0, 0) : rgb(90, 0, 0);
  fill(0, 0, W, 11, hdr, ox);
  text_at((W - text_px("ALERT", 1)) / 2, 2, "ALERT", ink, 1, ox);
  // Severity pips: 1 minor .. 4 extreme
  for (int i = 0; i < s->alert_sev && i < 4; ++i) fill(2 + i * 3, 4, 2, 2, ink, ox);

  if (!s_alert_lock[0]) alert_lock_for_visit(s);
  int scroll = 0;
  if (s_cur_id == PAGE_ALERT)
    scroll = s_anim ? s_alert_cycle
                    : (int)(((now - s_page_ms) / (uint32_t)NEWS_PX_MS) % (uint32_t)s_alert_cycle);
  text_at(W - scroll, 15, s_alert_lock, rgb(255, 120, 90), 1, ox);
}

// Next 4 h of nowcast: 16 bars × 15 min. Height is the AMS class of the
// wettest minute in the bar — light <2.5, moderate <7.6, heavy mm/h.
static uint32_t s_stk_intro_ms = 0;

static uint16_t stk_color(int cpct) {
  if (cpct > 0) return rgb(40, 220, 110);
  if (cpct < 0) return rgb(255, 72, 72);
  return rgb(190, 190, 200);
}

static void stk_line(int x0, int y0, int x1, int y1, uint16_t c, int ox) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    px(x0, y0, c, ox);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) {
      err += dy;
      x0 += sx;
    }
    if (e2 <= dx) {
      err += dx;
      y0 += sy;
    }
  }
}

static int stk_pct_w(int) { return 31; }  // sign + 3 digits + dot + %, 5×7

// +0.78% / -1.24% at 5×7. Two decimals under 10%, one above.
static void draw_stk_pct(int x, int y, int cpct, uint16_t c, int ox) {
  int mag = cpct < 0 ? -cpct : cpct;
  if (mag > 9999) mag = 9999;
  if (cpct < 0) fill(x, y + 3, 5, 1, c, ox);
  else {
    fill(x, y + 3, 5, 1, c, ox);
    vline(x + 2, y + 1, 5, c, ox);
  }
  x += 6;
  int whole = mag / 100, frac = mag % 100;
  if (whole >= 10) {
    dig5(x, y, whole / 10, 1, c, ox);
    x += 6;
  }
  dig5(x, y, whole % 10, 1, c, ox);
  x += 6;
  fill(x, y + 6, 1, 1, c, ox);
  x += 2;
  if (whole >= 10) {
    dig5(x, y, frac / 10, 1, c, ox);
    x += 6;
  } else {
    dig5(x, y, frac / 10, 1, c, ox);
    x += 6;
    dig5(x, y, frac % 10, 1, c, ox);
    x += 6;
  }
  draw_pct(x, y, c, ox);
}

static void draw_stk_spark(const home_state_t *s, int i, int y0, int y1, float intro, uint32_t now,
                           int ox) {
  int n = s->stk_n[i];
  if (n < 2) return;
  int lo = 0, hi = 0;
  for (int k = 0; k < n; ++k) {
    int v = s->stk_line[i][k];
    if (v < lo) lo = v;
    if (v > hi) hi = v;
  }
  if (hi - lo < 40) {
    int mid = (hi + lo) / 2;
    lo = mid - 20;
    hi = mid + 20;
  }
  int span = hi - lo;
  auto y_of = [&](int v) {
    int y = y1 - (v - lo) * (y1 - y0) / span;
    return clampi(y, y0, y1);
  };
  int yb = y_of(0);
  for (int x = 1; x < W - 1; x += 2) px(x, yb, rgb(36, 36, 44), ox);

  int shown = 1 + (int)(intro * (float)(n - 1) + 0.5f);
  if (shown < 2) shown = 2;
  if (shown > n) shown = n;
  uint16_t c = stk_color(s->stk_cpct[i]);
  int px0 = 1, py0 = y_of(s->stk_line[i][0]);
  for (int k = 1; k < shown; ++k) {
    int x = 1 + k * (W - 3) / (n - 1);
    int y = y_of(s->stk_line[i][k]);
    stk_line(px0, py0, x, y, c, ox);
    px0 = x;
    py0 = y;
  }
  int bead = shown - 1;
  if (intro >= 1.0f) bead = (int)((now / 70) % (uint32_t)n);
  int bx = 1 + bead * (W - 3) / (n - 1);
  int by = y_of(s->stk_line[i][bead]);
  px(bx, by, rgb(255, 255, 255), ox);
  if (by > y0) px(bx, by - 1, c, ox);
  if (by < y1) px(bx, by + 1, c, ox);
}

static void draw_page_stock(const home_state_t *s, int ox, uint32_t now) {
  static const char *kSym[2] = {"VOO", "VXUS"};
  uint16_t mute = rgb(150, 155, 170);
  float intro = 1.0f;
  if (s_stk_intro_ms) {
    intro = ease((float)(now - s_stk_intro_ms) / 1100.0f);
  }
  if (!s->stk_valid) {
    text_at(1, 2, "VOO", mute, 1, ox);
    text_at(1, 17, "VXUS", mute, 1, ox);
    draw_big_dash(36, 1, 1, mute, ox);
    draw_big_dash(36, 16, 1, mute, ox);
    page_dots(PAGE_STOCK, ox);
    return;
  }
  for (int i = 0; i < 2; ++i) {
    int y = i ? 16 : 1;
    int shown = (int)lroundf((float)s->stk_cpct[i] * intro);
    uint16_t c = stk_color(s->stk_cpct[i]);
    text_at(1, y, kSym[i], mute, 1, ox);
    draw_stk_pct(W - stk_pct_w(shown) - 1, y, shown, c, ox);
    draw_stk_spark(s, i, y + 8, y + 12, intro, now, ox);
  }
  page_dots(PAGE_STOCK, ox);
}

static void rain_axis(int base, uint16_t mute, int ox) {
  hline(0, base + 1, W, rgb(40, 40, 48), ox);
  for (int hr = 0; hr <= 4; ++hr) px(hr * 16 > 63 ? 63 : hr * 16, base + 2, mute, ox);
  const int y = base + 3;
  tiny_cap(0, y, 'N', mute, ox);
  tiny_cap(4, y, 'O', mute, ox);
  tiny_cap(8, y, 'W', mute, ox);
  for (int hr = 1; hr <= 3; ++hr) {
    int x = hr * 16;  // sit on the hour tick; x-3 ran "NOW" into "1H"
    dig3(x, y, hr, mute, ox);
    tiny_cap(x + 4, y, 'H', mute, ox);
  }
  dig3(W - 7, y, 4, mute, ox);
  tiny_cap(W - 3, y, 'H', mute, ox);
}

static void draw_page_rain(const home_state_t *s, int ox, uint32_t now) {
  // 16 fat bars, one per 15 min. Taller = heavier. Axis is time from now.
  const int NB = 16, SLOT = 15, BW = 3, base = 21;
  static const int kH[4] = {0, 4, 8, 12};
  uint16_t kind_c[4] = {rgb(80, 160, 255), rgb(80, 160, 255), rgb(235, 240, 255),
                        rgb(170, 140, 255)};
  uint16_t mute = rgb(120, 120, 135);
  uint16_t dry = rgb(28, 32, 42);
  nc_event_t ev;
  char t[12];
  if (!nowcast_event(s, &ev)) {
    text_at((W - text_px("NO DATA", 1)) / 2, 0, "NO DATA", mute, 1, ox);
    rain_axis(base, mute, ox);
    page_dots(PAGE_RAIN, ox);
    return;
  }

  static const char *kKind[4] = {"RAIN", "RAIN", "SNOW", "MIX"};
  if (ev.start < 0) snprintf(t, sizeof(t), "DRY 4H");
  else if (ev.start == 0) snprintf(t, sizeof(t), "%s NOW", kKind[ev.kind]);
  else if (ev.start < 60) snprintf(t, sizeof(t), "%s %dM", kKind[ev.kind], ev.start);
  else snprintf(t, sizeof(t), "%s %dH%02d", kKind[ev.kind], ev.start / 60, ev.start % 60);
  text_at((W - text_px(t, 1)) / 2, 0, t, ev.start < 0 ? mute : kind_c[ev.kind], 1, ox);

  for (int hr = 1; hr < 4; ++hr) vline(hr * 16, 9, base - 8, rgb(18, 18, 24), ox);

  for (int b = 0; b < NB; ++b) {
    int r = 0, k = NC_RAIN;
    int m0 = ev.now + b * SLOT, m1 = m0 + SLOT;
    if (m1 > HEY_HOME_NC_MIN) m1 = HEY_HOME_NC_MIN;
    for (int m = m0; m < m1; ++m)
      if (s->nc_rate[m] > r) {
        r = s->nc_rate[m];
        k = s->nc_type[m];
      }
    int h = kH[!r ? 0 : r < 25 ? 1 : r < 76 ? 2 : 3];
    int x = b * 4;
    if (h) fill(x, base - h + 1, BW, h, kind_c[k], ox);
    else fill(x, base, BW, 1, dry, ox);
  }
  // Left edge is now — blink so the axis origin is obvious.
  if ((now / 400) & 1) vline(0, 9, base - 8, rgb(255, 220, 120), ox);
  rain_axis(base, mute, ox);
  page_dots(PAGE_RAIN, ox);
}

static void draw_page(int page, const home_state_t *s, int ox, uint32_t now) {
  switch (page) {
    case PAGE_WX: draw_page_wx(s, ox, now); break;
    case PAGE_FC: draw_page_forecast(s, ox, now); break;
    case PAGE_HOURLY: draw_page_hourly(s, ox); break;
    case PAGE_CLOCK: draw_page_clock(s, ox, now); break;
    case PAGE_SUN: draw_page_sun(s, ox, now); break;
    case PAGE_MOON: draw_page_moon(s, ox); break;
    case PAGE_NEWS: draw_page_news(s, ox, now); break;
    case PAGE_IN: draw_page_indoor(s, ox); break;
    case PAGE_AQI: draw_page_aqi(s, ox); break;
    case PAGE_BUDDY: draw_page_buddy(s, ox, now); break;
    case PAGE_STOCK: draw_page_stock(s, ox, now); break;
    case PAGE_ALERT: draw_page_alert(s, ox, now); break;
    case PAGE_RAIN: draw_page_rain(s, ox, now); break;
    default: break;
  }
}

// Only indoor is static enough for the change-key cache below.
static bool page_needs_motion(int page) { return page != PAGE_IN; }

static void draw_overlays(const home_state_t *s, bool flash) {
  if (s->alert_active) {
    uint32_t p = (millis() / 20) % 100;
    uint8_t v = (uint8_t)(80 + (p < 50 ? p : 100 - p) * 3);
    hline(0, 0, W, rgb(v, 0, 0), 0);
  }
  uint16_t va = 0;
  if (s->va == VA_LISTEN) va = rgb(0, 160, 255);
  else if (s->va == VA_THINK) va = rgb(255, 190, 0);
  else if (s->va == VA_SPEAK) va = rgb(50, 230, 90);
  if (va) hline(0, H - 1, W, va, 0);
  if (flash) rect(0, 0, W, H, rgb(255, 0, 0), 0);
}

// ---- VA character (takes over the whole panel while working) ---------------
// One round head, state-driven eyes/mouth/props. Drawn every frame from loop()
// so the voice task can sit in HTTPS without freezing the face.
static void draw_va_character(const home_state_t *s, uint32_t now) {
  const bool listen = s->va == VA_LISTEN;
  const bool think = s->va == VA_THINK;
  // True speak = VA_SPEAK and amp is actually streaming (mouth follows PCM).
  const bool speak = s->va == VA_SPEAK && audio_is_playing();
  const bool speak_armed = s->va == VA_SPEAK;  // set just as play starts
  const int phase = (int)((now / 90) % 12);   // ~11 Hz motion clock
  const int bob = (phase < 6) ? 0 : 1;        // gentle vertical bob
  const uint8_t lvl = audio_play_level();

  // Black field only — match the weather buddy page (no mood wash).
  s_panel->fillScreenRGB888(0, 0, 0);

  const int cx = 32, cy = 15 + bob;
  const uint16_t face = rgb(255, 220, 160);
  const uint16_t face_d = rgb(230, 175, 110);
  const uint16_t eye = rgb(20, 18, 30);
  const uint16_t cheek = rgb(255, 150, 130);

  // Soft shadow under the head
  fill(cx - 10, cy + 11, 20, 2, rgb(0, 0, 0), 0);

  // Head + slight rim
  disc(cx, cy, 11, face, 0);
  // cheeks
  fill(cx - 8, cy + 2, 3, 2, cheek, 0);
  fill(cx + 6, cy + 2, 3, 2, cheek, 0);
  // chin shade
  hline(cx - 5, cy + 8, 11, face_d, 0);

  // Eyes — gaze + blink
  const bool blink = (phase == 0);
  int ex = 0, ey = 0;
  if (think) {
    ex = (phase / 3) % 2 ? 1 : -1;
    ey = -2;  // looking up at the thought dots
  } else if (listen) {
    ex = ((now / 400) & 1) ? 1 : -1;  // glance toward "sound"
  } else if (speak_armed) {
    ey = (lvl > 40) ? 1 : 0;
  }
  if (blink) {
    hline(cx - 5, cy - 1, 3, eye, 0);
    hline(cx + 3, cy - 1, 3, eye, 0);
  } else {
    fill(cx - 5 + ex, cy - 2 + ey, 3, 3, eye, 0);
    fill(cx + 3 + ex, cy - 2 + ey, 3, 3, eye, 0);
    // tiny highlight
    px(cx - 4 + ex, cy - 2 + ey, rgb(255, 255, 255), 0);
    px(cx + 4 + ex, cy - 2 + ey, rgb(255, 255, 255), 0);
  }

  // Mouth
  if (listen) {
    // small attentive smile
    hline(cx - 3, cy + 5, 7, eye, 0);
    px(cx - 3, cy + 4, eye, 0);
    px(cx + 3, cy + 4, eye, 0);
  } else if (think) {
    // pondering: little "o" or flat line alternating
    if (phase & 2) {
      rect(cx - 1, cy + 4, 3, 3, eye, 0);
    } else {
      hline(cx - 2, cy + 5, 5, eye, 0);
    }
  } else if (speak_armed) {
    // Mouth height tracks live PCM envelope (parallel with speech).
    int mh = speak ? (2 + (int)lvl * 5 / 255) : 1;
    if (mh < 1) mh = 1;
    if (mh > 7) mh = 7;
    // Keep the mouth inside the 64×32 head (cy+4 .. cy+4+mh-1 ≤ cy+10)
    if (cy + 4 + mh > 30) mh = 30 - (cy + 4);
    fill(cx - 3, cy + 4, 7, mh, eye, 0);
    fill(cx - 2, cy + 4, 5, mh > 1 ? mh - 1 : 1, rgb(40, 20, 30), 0);
  }

  // Props
  if (listen) {
    // sound arcs on the side the eyes glance toward
    int side = (ex >= 0) ? 1 : -1;
    uint16_t arc = rgb(40, 170, 255);
    int pulse = phase % 4;
    for (int a = 0; a <= pulse; ++a) {
      int x = cx + side * (14 + a * 3);
      if ((unsigned)x >= (unsigned)W) continue;
      px(x, cy - 3, arc, 0);
      px(x + side, cy - 1, arc, 0);
      px(x + side, cy + 1, arc, 0);
      px(x, cy + 3, arc, 0);
    }
  } else if (think) {
    // bouncing "…" above the head — the working indicator
    uint16_t dot = rgb(255, 200, 60);
    for (int i = 0; i < 3; ++i) {
      int rise = ((phase + i * 2) % 6);
      if (rise > 3) rise = 6 - rise;
      int dx = cx - 6 + i * 6;
      int dy = cy - 14 - rise;
      if (dy < 1) dy = 1;
      disc(dx, dy, i == (phase / 2) % 3 ? 2 : 1, dot, 0);
    }
  } else if (speak) {
    // speech puffs scale with loudness
    uint16_t puff = rgb(60, 230, 100);
    int n = 1 + (int)lvl * 3 / 255;
    for (int i = 0; i < n; ++i) {
      int px_ = cx + 14 + i * 4;
      int py = cy - 2 - i;
      if ((unsigned)px_ >= (unsigned)W || py < 0) continue;
      disc(px_, py, 1 + (i == n - 1), puff, 0);
    }
  }

  // Status strip (same colors as the idle VA pip)
  uint16_t bar = listen ? rgb(0, 160, 255) : think ? rgb(255, 190, 0) : rgb(50, 230, 90);
  hline(0, H - 1, W, bar, 0);
}

static void draw_timer_hero(const char *txt) {
  s_panel->fillScreenRGB888(0, 0, 0);
  int cw = text_px(txt, 2);
  text_at((W - cw) / 2, 8, txt, rgb(255, 165, 55), 2, 0);
}

static void start_slide(int to_id, const home_state_t *s, uint32_t now) {
  if (to_id == PAGE_NEWS) news_lock_for_visit();
  if (to_id == PAGE_ALERT) alert_lock_for_visit(s);
  if (to_id == PAGE_STOCK) s_stk_intro_ms = now;
  if (to_id == PAGE_BUDDY) buddy_pick_skit();
  s_next_id = to_id;
  s_anim = true;
  s_anim_ms = now;
}

static bool page_skipped(int page, const home_state_t *s) {
  bool weekend = s->clock_valid && (s->wday == 0 || s->wday == 6);
  return (page == PAGE_ALERT && !s->alert_active) || (page == PAGE_NEWS && news_latest_count() == 0) ||
         (page == PAGE_STOCK && weekend);
}

static bool rain_soon(const home_state_t *s) {
  nc_event_t ev;
  return nowcast_event(s, &ev) && ev.start >= 0;
}

// Rotation only — "show me the rain" still opens the rain page when dry.
static void pick_next_idle(const home_state_t *s, uint32_t now) {
  int next = s_page;
  do next = (next + 1) % PAGE_COUNT;
  while (page_skipped(next, s) || (next == PAGE_RAIN && !rain_soon(s)));
  start_slide(next, s, now);
}

// Written by the voice task, consumed by the render loop. Aligned word stores.
static volatile int s_req_page = -1;
static volatile uint32_t s_req_hold_ms = 0;
static bool s_hold = false;
static uint32_t s_hold_until = 0;

void display_show_page(int page, uint32_t hold_ms) {
  if (page < 0 || page >= PAGE_COUNT) return;
  s_req_hold_ms = hold_ms;
  s_req_page = page;
}

// ---- API ------------------------------------------------------------------
bool display_init(void) {
  HUB75_I2S_CFG::i2s_pins p = {pins::HUB_R1, pins::HUB_G1, pins::HUB_B1, pins::HUB_R2,
                               pins::HUB_G2, pins::HUB_B2, pins::HUB_A,  pins::HUB_B,
                               pins::HUB_C,  pins::HUB_D,  pins::HUB_E,  pins::HUB_LAT,
                               pins::HUB_OE, pins::HUB_CLK};
  HUB75_I2S_CFG cfg(HEY_HOME_PANEL_W, HEY_HOME_PANEL_H, 1, p);
  cfg.clkphase = false;
  cfg.double_buff = true;  // cleaner page slides
  s_panel = new MatrixPanel_I2S_DMA(cfg);
  if (!s_panel->begin()) {
    Serial.println("HUB75 begin() FAILED");
    return false;
  }
  s_panel->setBrightness8(110);
  // Clear both DMA backs so the first flip isn't half-stale rows
  s_panel->clearScreen();
  s_panel->flipDMABuffer();
  s_panel->clearScreen();
  s_panel->flipDMABuffer();
  s_page = PAGE_WX;
  s_cur_id = PAGE_WX;
  s_page_ms = millis();
  s_anim = false;
  s_last_key[0] = 0;
  Serial.println("HUB75 OK");
  return true;
}

void display_set_enabled(bool on) {
  if (!s_panel) return;
  if (on) s_panel->resumeDMAoutput();
  else s_panel->stopDMAoutput();
}

void display_set_brightness_pct(uint8_t pct) {
  if (!s_panel) return;
  if (pct > 100) pct = 100;
  static int last = -1;
  if (pct == last) return;
  last = pct;
  s_panel->setBrightness8((uint8_t)((pct * 255) / 100));
}

void display_splash(const char *line1, const char *line2) {
  if (!s_panel) return;
  s_panel->fillScreenRGB888(0, 0, 0);
  text_at(4, 6, line1, rgb(255, 255, 255), 1, 0);
  if (line2) text_at(4, 18, line2, rgb(80, 220, 140), 1, 0);
  s_panel->flipDMABuffer();
  s_anim = false;
  s_last_key[0] = 0;
}

void display_render(const home_state_t *s) {
  if (!s_panel || !s) return;

  uint32_t now = millis();
  int left = timers_seconds_left(s);
  bool timer = left > 0 || s->timer_flash;
  bool flash = (s->timer_flash || s->alarm_ringing) && ((now / 250) & 1);

  if (timer) {
    left = clampi(left < 0 ? 0 : left, 0, 99 * 60 + 59);
    char t[8];
    snprintf(t, sizeof(t), "%d:%02d", left / 60, left % 60);
    draw_timer_hero(t);
    draw_overlays(s, flash);
    s_panel->flipDMABuffer();
    s_anim = false;
    s_last_key[0] = 0;
    return;
  }

  // Voice session owns the panel — every frame, so HTTPS stalls don't freeze it.
  if (s->va == VA_LISTEN || s->va == VA_THINK || s->va == VA_SPEAK) {
    draw_va_character(s, now);
    s_panel->flipDMABuffer();
    s_anim = false;
    s_last_key[0] = 0;  // force a full idle redraw when VA drops back to IDLE
    return;
  }

  int req = s_req_page;
  if (req >= 0) {
    s_req_page = -1;
    if (page_skipped(req, s)) req = PAGE_WX;
    if (req != s_cur_id || s_anim) start_slide(req, s, now);
    else {
      s_page_ms = now;
      if (req == PAGE_BUDDY) buddy_pick_skit();
    }
    s_hold = true;
    s_hold_until = now + HEY_HOME_PAGE_ANIM_MS + s_req_hold_ms;
  }
  if (s_hold && (int32_t)(now - s_hold_until) >= 0) s_hold = false;

  // Advance carousel — news / alert stay until their text finishes scrolling
  uint32_t dwell = (uint32_t)HEY_HOME_PAGE_DWELL_MS;
  if (s_cur_id == PAGE_NEWS) dwell = news_dwell_ms();
  else if (s_cur_id == PAGE_ALERT) {
    dwell = (uint32_t)s_alert_cycle * (uint32_t)NEWS_PX_MS;
    if (dwell < 4000) dwell = 4000;
  }
  if (!s_anim && !s_hold && (now - s_page_ms) >= dwell) {
    pick_next_idle(s, now);
  }

  if (s_anim) {
    float t = (float)(now - s_anim_ms) / (float)HEY_HOME_PAGE_ANIM_MS;
    if (t >= 1.0f) {
      s_cur_id = s_next_id;
      s_page = s_cur_id;
      s_anim = false;
      s_page_ms = now;
      s_last_key[0] = 0;
    } else {
      int slide = (int)(ease(t) * (float)W + 0.5f);
      s_panel->fillScreenRGB888(0, 0, 0);
      draw_page(s_cur_id, s, -slide, now);       // current exits left
      draw_page(s_next_id, s, W - slide, now);  // next enters from right
      draw_overlays(s, flash);
      s_panel->flipDMABuffer();
      return;
    }
  }

  // Animated pages always redraw. Indoor skips if unchanged.
  if (page_needs_motion(s_cur_id)) {
    s_panel->fillScreenRGB888(0, 0, 0);
    draw_page(s_cur_id, s, 0, now);
    draw_overlays(s, flash);
    s_panel->flipDMABuffer();
    return;
  }

  char key[72];
  int fc0 = s->fc_valid ? (int)lroundf(s->fc_high_c[0] * 9.0f / 5.0f + 32.0f) : -1;
  int fc2 = s->fc_valid ? (int)lroundf(s->fc_high_c[2] * 9.0f / 5.0f + 32.0f) : -1;
  int fc4 = s->fc_valid ? (int)lroundf(s->fc_high_c[4] * 9.0f / 5.0f + 32.0f) : -1;
  snprintf(key, sizeof(key), "%d|%d:%02d|%d%d%d|%d%d%d|%d|%d%d%d|%d%d", s_page, s->hour, s->minute,
           s->wx_valid, (int)s->wx_code,
           s->wx_valid ? (int)lroundf(s->temp_out_c * 9.0f / 5.0f + 32.0f) : 0, s->in_valid,
           s->in_valid ? (int)lroundf(s->temp_in_c * 9.0f / 5.0f + 32.0f) : 0,
           s->in_valid ? (int)lroundf(s->rh_in) : 0, s->fc_valid ? 1 : 0, fc0, fc2, fc4,
           s->news_unread, flash ? 1 : 0);
  if (strcmp(key, s_last_key) == 0) return;
  memcpy(s_last_key, key, sizeof(s_last_key));

  s_panel->fillScreenRGB888(0, 0, 0);
  draw_page(s_cur_id, s, 0, now);
  draw_overlays(s, flash);
  s_panel->flipDMABuffer();
}

#else
bool display_init(void) { return true; }
void display_render(const home_state_t *) {}
void display_set_brightness_pct(uint8_t) {}
void display_set_enabled(bool) {}
void display_splash(const char *, const char *) {}
void display_show_page(int, uint32_t) {}
#endif
