#include "home_state.h"

#include "config.h"
#include "hh_log.h"

#include <string.h>

static home_state_t g_state;

home_state_t *home_state_get(void) { return &g_state; }

void home_state_init_defaults(home_state_t *s) {
  memset(s, 0, sizeof(*s));
  s->home_lat = HEY_HOME_LAT;
  s->home_lon = HEY_HOME_LON;
  strncpy(s->home_place, HEY_HOME_PLACE, sizeof(s->home_place) - 1);
  strncpy(s->home_tz, HEY_HOME_TZ, sizeof(s->home_tz) - 1);
  s->volume_pct = 90;
  s->volume_before_mute = 90;
  s->brightness_pct = HEY_HOME_DAY_BRIGHTNESS;
  s->night_brightness_pct = HEY_HOME_NIGHT_BRIGHTNESS;
  s->quiet_start_min = HEY_HOME_QUIET_START_MIN;
  s->quiet_end_min = HEY_HOME_QUIET_END_MIN;
  s->use_12h = true;
  s->va = VA_IDLE;
}

void home_state_set_va(va_state_t va) {
  static const char *kNames[] = {"IDLE", "LISTEN", "THINK", "SPEAK", "BARGE"};
  if (g_state.va != va) {
    HH_LOG("va", "%s -> %s", kNames[g_state.va], kNames[va]);
  }
  g_state.va = va;
}
