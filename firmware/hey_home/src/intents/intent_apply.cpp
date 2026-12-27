#include "app_services.h"
#include "audio_path.h"
#include "config.h"

#include <stdio.h>
#include <string.h>

bool intent_apply(home_state_t *s, const intent_t *intent, char *spoken_reply,
                  size_t reply_sz) {
  if (!s || !intent || !spoken_reply || reply_sz == 0) return false;
  spoken_reply[0] = 0;
  if (!intent->handled) return false;

  switch (intent->kind) {
    case INTENT_STOP:
      voice_pipeline_cancel(s);
      audio_earcon_stop();
      snprintf(spoken_reply, reply_sz, "Okay.");
      return true;
    case INTENT_VOLUME_UP: {
      int v = s->volume_pct + 10;
      if (v > 100) v = 100;
      s->volume_pct = (uint8_t)v;
      s->muted = false;
      audio_set_volume_pct(s->volume_pct);
      audio_set_muted(false);
      nvs_save_runtime(s);
      snprintf(spoken_reply, reply_sz, "Volume %d.", s->volume_pct);
      return true;
    }
    case INTENT_VOLUME_DOWN: {
      int v = (int)s->volume_pct - 10;
      if (v < 0) v = 0;
      s->volume_pct = (uint8_t)v;
      audio_set_volume_pct(s->volume_pct);
      nvs_save_runtime(s);
      snprintf(spoken_reply, reply_sz, "Volume %d.", s->volume_pct);
      return true;
    }
    case INTENT_VOLUME_SET:
      s->volume_pct = (uint8_t)(intent->value < 0 ? 0 : (intent->value > 100 ? 100 : intent->value));
      s->muted = false;
      audio_set_volume_pct(s->volume_pct);
      audio_set_muted(false);
      nvs_save_runtime(s);
      snprintf(spoken_reply, reply_sz, "Volume %d.", s->volume_pct);
      return true;
    case INTENT_MUTE:
      if (!s->muted) s->volume_before_mute = s->volume_pct;
      s->muted = true;
      audio_set_muted(true);
      nvs_save_runtime(s);
      snprintf(spoken_reply, reply_sz, "Muted.");
      return true;
    case INTENT_UNMUTE:
      s->muted = false;
      s->volume_pct = s->volume_before_mute ? s->volume_before_mute : 50;
      audio_set_muted(false);
      audio_set_volume_pct(s->volume_pct);
      nvs_save_runtime(s);
      snprintf(spoken_reply, reply_sz, "Unmuted.");
      return true;
    case INTENT_TIMER_SET:
      if (timers_set_seconds(s, intent->value)) {
        snprintf(spoken_reply, reply_sz, "Timer set for %d seconds.", intent->value);
      } else {
        snprintf(spoken_reply, reply_sz, "I can't add another timer.");
      }
      return true;
    case INTENT_TIMER_CANCEL:
      timers_cancel(s);
      snprintf(spoken_reply, reply_sz, "Timer canceled.");
      return true;
    case INTENT_TIMER_STATUS: {
      int left = timers_seconds_left(s);
      if (left <= 0)
        snprintf(spoken_reply, reply_sz, "No timer is running.");
      else
        snprintf(spoken_reply, reply_sz, "%d seconds left.", left);
      return true;
    }
    case INTENT_ALARM_SET:
      alarms_set(s, intent->value);
      nvs_save_runtime(s);
      snprintf(spoken_reply, reply_sz, "Alarm set for %d:%02d.", intent->value / 60,
               intent->value % 60);
      return true;
    case INTENT_ALARM_CANCEL:
      alarms_cancel(s);
      nvs_save_runtime(s);
      snprintf(spoken_reply, reply_sz, "Alarm canceled.");
      return true;
    case INTENT_ALARM_SNOOZE:
      alarms_snooze(s, 9);
      snprintf(spoken_reply, reply_sz, "Snoozed nine minutes.");
      return true;
    case INTENT_DND_ON:
      s->dnd = true;
      nvs_save_runtime(s);
      snprintf(spoken_reply, reply_sz, "Do not disturb on.");
      return true;
    case INTENT_DND_OFF:
      s->dnd = false;
      nvs_save_runtime(s);
      snprintf(spoken_reply, reply_sz, "Do not disturb off.");
      return true;
    case INTENT_NIGHT_MODE:
      s->night_override = true;
      s->brightness_pct = s->night_brightness_pct;
      display_set_brightness_pct(s->brightness_pct);
      snprintf(spoken_reply, reply_sz, "Night mode.");
      return true;
    case INTENT_BRIGHT_MODE:
      s->night_override = true;
      s->brightness_pct = HEY_HOME_DAY_BRIGHTNESS;
      display_set_brightness_pct(s->brightness_pct);
      snprintf(spoken_reply, reply_sz, "Bright mode.");
      return true;
    case INTENT_NEWS_ANY_NEW:
      snprintf(spoken_reply, reply_sz, s->news_unread ? "Yes, there is new news."
                                                      : "No new news right now.");
      return true;
    case INTENT_NEWS_BRIEF:
      // Caller (voice pipeline) fetches RSS + LLM; we only flag the kind.
      snprintf(spoken_reply, reply_sz, "");
      return true;
    case INTENT_LOCAL_QUERY_TIME:
      if (!s->clock_valid) {
        snprintf(spoken_reply, reply_sz, "I don't have the time yet.");
      } else if (s->use_12h) {
        int h12 = s->hour % 12;
        if (h12 == 0) h12 = 12;
        snprintf(spoken_reply, reply_sz, "It's %d:%02d %s.", h12, s->minute,
                 s->hour >= 12 ? "PM" : "AM");
      } else {
        snprintf(spoken_reply, reply_sz, "It's %02d:%02d.", s->hour, s->minute);
      }
      return true;
    case INTENT_LOCAL_QUERY_INDOOR:
      if (!s->in_valid)
        snprintf(spoken_reply, reply_sz, "Indoor sensor not ready.");
      else
        snprintf(spoken_reply, reply_sz, "Inside it's %.0f degrees and %.0f percent humidity.",
                 s->temp_in_c * 9.0 / 5.0 + 32.0, s->rh_in);
      return true;
    case INTENT_LOCAL_QUERY_WEATHER:
      if (!s->wx_valid)
        snprintf(spoken_reply, reply_sz, "Weather not ready.");
      else
        snprintf(spoken_reply, reply_sz, "Outside it's about %.0f degrees Fahrenheit.",
                 s->temp_out_c * 9.0 / 5.0 + 32.0);
      return true;
    case INTENT_SHOW_PAGE:
      display_show_page(intent->value, HEY_HOME_PAGE_HOLD_MS);
      snprintf(spoken_reply, reply_sz, "Okay.");
      return true;
    default:
      return false;
  }
}
