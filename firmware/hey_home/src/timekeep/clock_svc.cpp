#include "app_services.h"
#include "config.h"
#include "hh_log.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static bool looks_posix_tz(const char *s) {
  for (const char *p = s; *p; ++p) {
    if (isdigit((unsigned char)*p) || *p == ',' || *p == '/') return true;
  }
  return false;
}

// Tiny US name → POSIX map. Raw POSIX strings pass through.
static const char *resolve_tz(const char *name_or_posix) {
  if (!name_or_posix || !*name_or_posix) return nullptr;
  if (looks_posix_tz(name_or_posix)) return name_or_posix;

  struct {
    const char *key;
    const char *posix;
  } kMap[] = {
      {"eastern", "EST5EDT,M3.2.0,M11.1.0"},
      {"est", "EST5EDT,M3.2.0,M11.1.0"},
      {"edt", "EST5EDT,M3.2.0,M11.1.0"},
      {"central", "CST6CDT,M3.2.0,M11.1.0"},
      {"cst", "CST6CDT,M3.2.0,M11.1.0"},
      {"cdt", "CST6CDT,M3.2.0,M11.1.0"},
      {"mountain", "MST7MDT,M3.2.0,M11.1.0"},
      {"mst", "MST7MDT,M3.2.0,M11.1.0"},
      {"mdt", "MST7MDT,M3.2.0,M11.1.0"},
      {"pacific", "PST8PDT,M3.2.0,M11.1.0"},
      {"pst", "PST8PDT,M3.2.0,M11.1.0"},
      {"pdt", "PST8PDT,M3.2.0,M11.1.0"},
      {"arizona", "MST7"},
      {"alaska", "AKST9AKDT,M3.2.0,M11.1.0"},
      {"hawaii", "HST10"},
      {"utc", "UTC0"},
      {"gmt", "GMT0"},
  };
  for (auto &e : kMap) {
    if (strcasecmp(name_or_posix, e.key) == 0) return e.posix;
  }
  // "US Central", "Central Time", etc. — substring match without strcasestr.
  for (auto &e : kMap) {
    size_t n = strlen(e.key);
    for (const char *p = name_or_posix; *p; ++p) {
      if (strncasecmp(p, e.key, n) == 0) return e.posix;
    }
  }
  return nullptr;
}

bool clock_apply_timezone(home_state_t *s, const char *name_or_posix, char *out,
                          size_t out_sz) {
  if (!s || !out || out_sz < 8) return false;
  out[0] = 0;
  const char *posix = resolve_tz(name_or_posix);
  if (!posix) {
    snprintf(out, out_sz,
             "Unknown timezone \"%s\". Try eastern/central/mountain/pacific or a POSIX TZ.",
             name_or_posix ? name_or_posix : "?");
    return false;
  }
  configTzTime(posix, "pool.ntp.org", "time.nist.gov");
  strncpy(s->home_tz, posix, sizeof(s->home_tz) - 1);
  s->home_tz[sizeof(s->home_tz) - 1] = 0;
  nvs_save_runtime(s);
  HH_LOG("clock", "tz -> %s", s->home_tz);
  snprintf(out, out_sz, "Timezone set to %s.", s->home_tz);
  return true;
}

bool clock_init(void) {
  home_state_t *s = home_state_get();
  const char *tz = (s && s->home_tz[0]) ? s->home_tz : HEY_HOME_TZ;
  configTzTime(tz, "pool.ntp.org", "time.nist.gov");
  return true;
}

void clock_update(home_state_t *s) {
  if (!s) return;
  struct tm ti;
  if (!getLocalTime(&ti, 10)) {
    s->clock_valid = false;
    return;
  }
  s->hour = ti.tm_hour;
  s->minute = ti.tm_min;
  s->second = ti.tm_sec;
  s->wday = ti.tm_wday;
  s->clock_valid = true;
}

bool clock_in_quiet_hours(const home_state_t *s) {
  if (!s || !s->clock_valid) return false;
  int now = s->hour * 60 + s->minute;
  int a = s->quiet_start_min;
  int b = s->quiet_end_min;
  if (a == b) return false;
  if (a < b) return now >= a && now < b;
  // wraps midnight
  return now >= a || now < b;
}

void clock_apply_night_brightness(home_state_t *s) {
  if (!s) return;
  if (s->night_override) return;
  if (clock_in_quiet_hours(s) || s->dnd) {
    s->brightness_pct = s->night_brightness_pct;
  } else {
    s->brightness_pct = HEY_HOME_DAY_BRIGHTNESS;
  }
  display_set_brightness_pct(s->brightness_pct);
}

#else
bool clock_init(void) { return true; }
void clock_update(home_state_t *) {}
bool clock_in_quiet_hours(const home_state_t *) { return false; }
void clock_apply_night_brightness(home_state_t *) {}
bool clock_apply_timezone(home_state_t *, const char *, char *out, size_t out_sz) {
  if (out && out_sz) out[0] = 0;
  return false;
}
#endif
