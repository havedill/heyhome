#include "intents.h"

#include "display_face.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void tolower_copy(const char *in, char *out, size_t out_sz) {
  size_t i = 0;
  for (; in[i] && i + 1 < out_sz; ++i) {
    out[i] = (char)tolower((unsigned char)in[i]);
  }
  out[i] = '\0';
}

static bool has(const char *hay, const char *needle) {
  return strstr(hay, needle) != nullptr;
}

static int parse_int_after(const char *s, const char *key) {
  const char *p = strstr(s, key);
  if (!p) return -1;
  p += strlen(key);
  while (*p && !isdigit((unsigned char)*p)) ++p;
  if (!*p) return -1;
  return atoi(p);
}

static int parse_duration_seconds(const char *s) {
  // "10 minute", "10 minutes", "90 seconds", "1 hour", "2 hours"
  int n = -1;
  // find first integer
  for (const char *p = s; *p; ++p) {
    if (isdigit((unsigned char)*p)) {
      n = atoi(p);
      break;
    }
  }
  if (n < 0) return -1;
  if (has(s, "hour")) return n * 3600;
  if (has(s, "minute") || has(s, "min")) return n * 60;
  if (has(s, "second") || has(s, "sec")) return n;
  // bare "timer for 10" → minutes
  if (has(s, "timer")) return n * 60;
  return n;
}

static int parse_clock_minutes(const char *s) {
  // "7 am", "7:30", "7:30 pm", "19:00"
  int h = -1, m = 0;
  for (const char *p = s; *p; ++p) {
    if (isdigit((unsigned char)*p)) {
      h = atoi(p);
      const char *q = p;
      while (isdigit((unsigned char)*q)) ++q;
      if (*q == ':' && isdigit((unsigned char)q[1])) {
        m = atoi(q + 1);
      }
      break;
    }
  }
  if (h < 0) return -1;
  bool pm = has(s, "p.m") || has(s, "pm");
  bool am = has(s, "a.m") || has(s, "am");
  if (pm && h < 12) h += 12;
  if (am && h == 12) h = 0;
  if (h > 23) h %= 24;
  if (m < 0 || m > 59) m = 0;
  return h * 60 + m;
}

// "show me the forecast" → page; -1 when no page keyword. Order matters:
// specific words before "weather", which appears in many of them.
static int parse_page(const char *s) {
  if (has(s, "forecast") || has(s, "week")) return PAGE_FC;
  if (has(s, "rain") || has(s, "snow") || has(s, "precip")) return PAGE_RAIN;
  if (has(s, "hourly") || has(s, "next few hours")) return PAGE_HOURLY;
  if (has(s, "sun")) return PAGE_SUN;
  if (has(s, "moon")) return PAGE_MOON;
  if (has(s, "air quality") || has(s, "aqi") || has(s, "uv index") || has(s, "pollution"))
    return PAGE_AQI;
  if (has(s, "alert") || has(s, "warning")) return PAGE_ALERT;
  if (has(s, "clock") || has(s, "time")) return PAGE_CLOCK;
  if (has(s, "news") || has(s, "headlines")) return PAGE_NEWS;
  if (has(s, "inside") || has(s, "indoor")) return PAGE_IN;
  if (has(s, "buddy")) return PAGE_BUDDY;
  if (has(s, "stock") || has(s, "voo") || has(s, "vxus") || has(s, "market")) return PAGE_STOCK;
  if (has(s, "weather")) return PAGE_WX;
  return -1;
}

intent_t intent_parse(const char *transcript) {
  intent_t out{};
  out.kind = INTENT_NONE;
  out.value = 0;
  out.handled = false;
  if (!transcript || !*transcript) return out;

  char s[256];
  tolower_copy(transcript, s, sizeof(s));

  // Stop / cancel barge
  if (has(s, "never mind") || has(s, "nevermind") || has(s, "cancel") ||
      (has(s, "stop") && !has(s, "stopwatch"))) {
    out.kind = INTENT_STOP;
    out.handled = true;
    return out;
  }

  // Volume
  if (has(s, "unmute")) {
    out.kind = INTENT_UNMUTE;
    out.handled = true;
    return out;
  }
  if (has(s, "mute") || has(s, "silence")) {
    out.kind = INTENT_MUTE;
    out.handled = true;
    return out;
  }
  if (has(s, "volume up") || has(s, "louder") || has(s, "turn it up")) {
    out.kind = INTENT_VOLUME_UP;
    out.handled = true;
    return out;
  }
  if (has(s, "volume down") || has(s, "quieter") || has(s, "softer") ||
      has(s, "turn it down")) {
    out.kind = INTENT_VOLUME_DOWN;
    out.handled = true;
    return out;
  }
  if (has(s, "set volume") || has(s, "volume to") || has(s, "volume percent")) {
    int v = parse_int_after(s, "volume");
    if (v < 0) v = parse_int_after(s, "to");
    if (v >= 0) {
      if (v > 100) v = 100;
      out.kind = INTENT_VOLUME_SET;
      out.value = v;
      out.handled = true;
      return out;
    }
  }
  // "volume 50"
  if (has(s, "volume")) {
    int v = parse_int_after(s, "volume");
    if (v >= 0 && v <= 100) {
      out.kind = INTENT_VOLUME_SET;
      out.value = v;
      out.handled = true;
      return out;
    }
  }

  // DND / night
  if (has(s, "do not disturb") || has(s, "don't disturb") || has(s, "dnd")) {
    if (has(s, "off") || has(s, "disable") || has(s, "end")) {
      out.kind = INTENT_DND_OFF;
    } else {
      out.kind = INTENT_DND_ON;
    }
    out.handled = true;
    return out;
  }
  if (has(s, "night mode")) {
    out.kind = INTENT_NIGHT_MODE;
    out.handled = true;
    return out;
  }
  if (has(s, "bright mode") || has(s, "day mode")) {
    out.kind = INTENT_BRIGHT_MODE;
    out.handled = true;
    return out;
  }

  // Page jump — before news / local queries, which would grab "weather" / "news".
  // Timers and alarms keep their own phrasing ("timer" contains "time").
  if ((has(s, "show") || has(s, "display") || has(s, "go to") || has(s, "switch to")) &&
      !has(s, "timer") && !has(s, "alarm")) {
    int page = parse_page(s);
    if (page >= 0) {
      out.kind = INTENT_SHOW_PAGE;
      out.value = page;
      out.handled = true;
      return out;
    }
  }

  // News
  if (has(s, "any new news") || has(s, "any news new") || has(s, "is there new news")) {
    out.kind = INTENT_NEWS_ANY_NEW;
    out.handled = true;
    return out;
  }
  if (has(s, "what's the news") || has(s, "whats the news") || has(s, "news brief") ||
      has(s, "give me the headlines") || has(s, "headlines") ||
      (has(s, "the news") && (has(s, "tell") || has(s, "read") || has(s, "what")))) {
    out.kind = INTENT_NEWS_BRIEF;
    out.handled = true;
    return out;
  }

  // Timers
  if (has(s, "cancel timer") || has(s, "stop timer")) {
    out.kind = INTENT_TIMER_CANCEL;
    out.handled = true;
    return out;
  }
  if (has(s, "how much time") || has(s, "time left") || has(s, "timer left")) {
    out.kind = INTENT_TIMER_STATUS;
    out.handled = true;
    return out;
  }
  if (has(s, "timer") || (has(s, "set a") && has(s, "minute"))) {
    int sec = parse_duration_seconds(s);
    if (sec > 0) {
      out.kind = INTENT_TIMER_SET;
      out.value = sec;
      out.handled = true;
      return out;
    }
  }

  // Alarms
  if (has(s, "snooze")) {
    out.kind = INTENT_ALARM_SNOOZE;
    out.handled = true;
    return out;
  }
  if (has(s, "cancel alarm") || has(s, "stop alarm") || has(s, "disable alarm")) {
    out.kind = INTENT_ALARM_CANCEL;
    out.handled = true;
    return out;
  }
  if (has(s, "alarm")) {
    int mins = parse_clock_minutes(s);
    if (mins >= 0) {
      out.kind = INTENT_ALARM_SET;
      out.value = mins;
      out.handled = true;
      return out;
    }
  }

  // Local queries
  if (has(s, "what time") || has(s, "what's the time") || has(s, "whats the time")) {
    out.kind = INTENT_LOCAL_QUERY_TIME;
    out.handled = true;
    return out;
  }
  if (has(s, "humidity") || has(s, "temperature inside") || has(s, "indoor temp") ||
      has(s, "how hot is it inside") || has(s, "how cold is it inside")) {
    out.kind = INTENT_LOCAL_QUERY_INDOOR;
    out.handled = true;
    return out;
  }
  if (has(s, "weather") || has(s, "temperature outside") || has(s, "outdoor temp")) {
    out.kind = INTENT_LOCAL_QUERY_WEATHER;
    out.handled = true;
    return out;
  }

  return out;
}
