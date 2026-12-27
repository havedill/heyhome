#if defined(HEY_HOME_NATIVE)
#include "display_face.h"
#include "intents.h"
#include "pcm_resample.h"
#include "ws_frame.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static void expect_kind(const char *utterance, intent_kind_t kind) {
  intent_t i = intent_parse(utterance);
  if (i.kind != kind || !i.handled) {
    std::printf("FAIL: '%s' -> kind=%d handled=%d (want %d)\n", utterance, (int)i.kind,
                (int)i.handled, (int)kind);
    std::exit(1);
  }
}

static void expect_page(const char *utterance, int page) {
  intent_t i = intent_parse(utterance);
  if (i.kind != INTENT_SHOW_PAGE || i.value != page) {
    std::printf("FAIL: '%s' -> kind=%d page=%d (want page %d)\n", utterance, (int)i.kind,
                i.value, page);
    std::exit(1);
  }
}

static void ws_frame_tests() {
  const uint8_t mask[4] = {0x11, 0x22, 0x33, 0x44};
  const uint64_t lens[] = {0, 5, 125, 126, 65535, 65536, 300000};
  const size_t hlens[] = {6, 6, 6, 8, 8, 14, 14};
  for (int k = 0; k < 7; ++k) {
    uint8_t hdr[14];
    size_t n = ws_encode_header(hdr, WS_OP_TEXT, lens[k], mask);
    assert(n == hlens[k]);
    assert(hdr[0] == 0x81 && (hdr[1] & 0x80));
    for (size_t cut = 0; cut < n; ++cut) {
      ws_hdr_t h;
      assert(ws_parse_header(hdr, cut, &h) == 0);
    }
    ws_hdr_t h;
    assert(ws_parse_header(hdr, n, &h) == n);
    assert(h.fin && h.opcode == WS_OP_TEXT && h.masked && h.len == lens[k]);
    assert(memcmp(h.mask, mask, 4) == 0);
  }
  // Unmasked server frame: 16-bit length, continuation, no FIN.
  const uint8_t srv[] = {0x00, 126, 0x01, 0x00};
  ws_hdr_t h;
  assert(ws_parse_header(srv, sizeof(srv), &h) == 4);
  assert(!h.fin && h.opcode == WS_OP_CONT && !h.masked && h.len == 256);
  // RFC 6455 5.7 masked "Hello".
  uint8_t hello[] = {'H', 'e', 'l', 'l', 'o'};
  const uint8_t m2[4] = {0x37, 0xfa, 0x21, 0x3d};
  ws_apply_mask(hello, 5, m2);
  const uint8_t want[] = {0x7f, 0x9f, 0x4d, 0x51, 0x58};
  assert(memcmp(hello, want, 5) == 0);
}

static void resample_tests() {
  // Constant stays constant; 2 in -> 3 out.
  up24_t st{};
  int16_t in[512], out[768];
  for (int i = 0; i < 512; ++i) in[i] = 1000;
  assert(up24_process(&st, in, 512, out) == 768);
  for (int i = 0; i < 768; ++i) assert(out[i] == 1000);
  // A 16 kHz ramp of +30/sample is a 24 kHz ramp of +20/sample, across chunk joins.
  up24_t r{};
  int16_t ramp_out[3 * 64];
  size_t o = 0;
  for (int chunk = 0; chunk < 4; ++chunk) {
    int16_t ramp[32];
    for (int i = 0; i < 32; ++i) ramp[i] = (int16_t)((chunk * 32 + i) * 30);
    o += up24_process(&r, ramp, 32, ramp_out + o);
  }
  assert(o == 192);
  for (size_t i = 2; i < o; ++i) {
    int d = ramp_out[i] - ramp_out[i - 1];
    assert(d >= 19 && d <= 21);
  }
}

int main() {
  ws_frame_tests();
  resample_tests();
  std::puts("native ws/resample tests OK");

  expect_kind("volume up", INTENT_VOLUME_UP);
  expect_kind("set volume to 30", INTENT_VOLUME_SET);
  intent_t v = intent_parse("volume 50");
  assert(v.kind == INTENT_VOLUME_SET && v.value == 50);

  expect_kind("mute", INTENT_MUTE);
  expect_kind("unmute", INTENT_UNMUTE);
  expect_kind("stop", INTENT_STOP);
  expect_kind("nevermind", INTENT_STOP);

  expect_kind("set a 10 minute timer", INTENT_TIMER_SET);
  intent_t t = intent_parse("timer for 90 seconds");
  assert(t.kind == INTENT_TIMER_SET && t.value == 90);

  expect_kind("alarm for 7 am", INTENT_ALARM_SET);
  expect_kind("snooze", INTENT_ALARM_SNOOZE);
  expect_kind("do not disturb", INTENT_DND_ON);
  expect_kind("disable do not disturb", INTENT_DND_OFF);
  expect_kind("what's the news", INTENT_NEWS_BRIEF);
  expect_kind("any new news", INTENT_NEWS_ANY_NEW);
  expect_kind("what time is it", INTENT_LOCAL_QUERY_TIME);

  expect_page("show me the forecast", PAGE_FC);
  expect_page("show me the weather forecast", PAGE_FC);
  expect_page("show the moon", PAGE_MOON);
  expect_page("show air quality", PAGE_AQI);
  expect_page("show me the next few hours", PAGE_HOURLY);
  expect_page("show me the rain", PAGE_RAIN);
  expect_page("display the sunset", PAGE_SUN);
  expect_page("show the weather", PAGE_WX);
  expect_page("go to the news", PAGE_NEWS);
  expect_page("show me the stocks", PAGE_STOCK);
  expect_page("show voo", PAGE_STOCK);
  expect_page("display vxus", PAGE_STOCK);
  expect_kind("what's the weather", INTENT_LOCAL_QUERY_WEATHER);
  expect_kind("what's the news", INTENT_NEWS_BRIEF);
  expect_kind("show me how much time is left on the timer", INTENT_TIMER_STATUS);

  intent_t open = intent_parse("who invented the transistor");
  assert(open.kind == INTENT_NONE && !open.handled);

  std::puts("native intent tests OK");
  return 0;
}
#endif
