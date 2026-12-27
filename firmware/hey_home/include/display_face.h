#pragma once

#include "home_state.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  PAGE_WX = 0,
  PAGE_FC,
  PAGE_HOURLY,
  PAGE_CLOCK,
  PAGE_SUN,
  PAGE_MOON,
  PAGE_NEWS,
  PAGE_IN,
  PAGE_AQI,
  PAGE_BUDDY,
  PAGE_STOCK,  // VOO / VXUS day % + sparkline
  PAGE_ALERT,  // only in rotation while an NWS alert is active
  PAGE_RAIN,   // 4 h nowcast; only in rotation while precip is on the way
  PAGE_COUNT
} face_page_t;

bool display_init(void);
void display_render(const home_state_t *s);
void display_set_brightness_pct(uint8_t pct);
/** Jump to page and hold it (no carousel advance) for hold_ms. Safe from any task. */
void display_show_page(int page, uint32_t hold_ms);

#ifdef __cplusplus
}
#endif
