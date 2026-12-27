#include "app_services.h"
#include "audio_path.h"

#ifndef HEY_HOME_NATIVE
#include <Arduino.h>
#else
#include <stdint.h>
static uint32_t millis() { return 0; }
#endif

#include <string.h>

void timers_tick(home_state_t *s) {
  if (!s) return;
  uint32_t now = millis();
  bool any_fire = false;
  for (int i = 0; i < HEY_HOME_MAX_TIMERS; ++i) {
    if (s->timers[i].fire_ms == 0) continue;
    if ((int64_t)now >= s->timers[i].fire_ms) {
      s->timers[i].fire_ms = 0;
      any_fire = true;
    }
  }
  if (any_fire) {
    s->timer_flash = true;
    if (!(s->dnd && !s->alarm_ringing)) {
      audio_earcon_chime();
    } else {
      audio_earcon_chime();  // timers still chime; DND suppresses non-alarm blips elsewhere
    }
  }
}

bool timers_set_seconds(home_state_t *s, int seconds) {
  if (!s || seconds <= 0) return false;
  for (int i = 0; i < HEY_HOME_MAX_TIMERS; ++i) {
    if (s->timers[i].fire_ms == 0) {
      s->timers[i].fire_ms = (int64_t)millis() + (int64_t)seconds * 1000;
      snprintf(s->timers[i].label, sizeof(s->timers[i].label), "%ds", seconds);
      s->timer_flash = false;
      return true;
    }
  }
  return false;
}

void timers_cancel(home_state_t *s) {
  if (!s) return;
  memset(s->timers, 0, sizeof(s->timers));
  s->timer_flash = false;
}

int timers_seconds_left(const home_state_t *s) {
  if (!s) return 0;
  int64_t now = (int64_t)millis();
  int best = 0;
  for (int i = 0; i < HEY_HOME_MAX_TIMERS; ++i) {
    if (s->timers[i].fire_ms <= now) continue;
    int left = (int)((s->timers[i].fire_ms - now) / 1000);
    if (left > best) best = left;
  }
  return best;
}

bool alarms_set(home_state_t *s, int minutes_of_day) {
  if (!s || minutes_of_day < 0 || minutes_of_day >= 24 * 60) return false;
  for (int i = 0; i < HEY_HOME_MAX_ALARMS; ++i) {
    if (!s->alarms[i].enabled) {
      s->alarms[i].hour = minutes_of_day / 60;
      s->alarms[i].minute = minutes_of_day % 60;
      s->alarms[i].enabled = true;
      s->alarms[i].fired_today = false;
      return true;
    }
  }
  // overwrite slot 0
  s->alarms[0].hour = minutes_of_day / 60;
  s->alarms[0].minute = minutes_of_day % 60;
  s->alarms[0].enabled = true;
  s->alarms[0].fired_today = false;
  return true;
}

void alarms_cancel(home_state_t *s) {
  if (!s) return;
  memset(s->alarms, 0, sizeof(s->alarms));
  s->alarm_ringing = false;
}

void alarms_snooze(home_state_t *s, int snooze_min) {
  if (!s) return;
  s->alarm_ringing = false;
  int now_m = s->hour * 60 + s->minute + snooze_min;
  now_m %= 24 * 60;
  alarms_set(s, now_m);
}

void alarms_tick(home_state_t *s) {
  if (!s || !s->clock_valid) return;
  for (int i = 0; i < HEY_HOME_MAX_ALARMS; ++i) {
    if (!s->alarms[i].enabled) continue;
    if (s->alarms[i].hour == s->hour && s->alarms[i].minute == s->minute) {
      if (!s->alarms[i].fired_today) {
        s->alarms[i].fired_today = true;
        s->alarm_ringing = true;
        audio_earcon_chime();  // alarms exempt from DND
      }
    } else if (s->alarms[i].minute != s->minute) {
      // reset fired flag once minute passes
      if (s->alarms[i].fired_today &&
          !(s->alarms[i].hour == s->hour && s->alarms[i].minute == s->minute)) {
        // keep fired_today until hour rolls — simple: clear when minute differs after match window
      }
    }
    // Clear fired_today at midnight
    if (s->hour == 0 && s->minute == 0) s->alarms[i].fired_today = false;
  }
}
