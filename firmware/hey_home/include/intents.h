#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  INTENT_NONE = 0,
  INTENT_STOP,
  INTENT_VOLUME_UP,
  INTENT_VOLUME_DOWN,
  INTENT_VOLUME_SET,
  INTENT_MUTE,
  INTENT_UNMUTE,
  INTENT_TIMER_SET,
  INTENT_TIMER_CANCEL,
  INTENT_TIMER_STATUS,
  INTENT_ALARM_SET,
  INTENT_ALARM_CANCEL,
  INTENT_ALARM_SNOOZE,
  INTENT_DND_ON,
  INTENT_DND_OFF,
  INTENT_NIGHT_MODE,
  INTENT_BRIGHT_MODE,
  INTENT_NEWS_BRIEF,
  INTENT_NEWS_ANY_NEW,
  INTENT_LOCAL_QUERY_TIME,
  INTENT_LOCAL_QUERY_WEATHER,
  INTENT_LOCAL_QUERY_INDOOR,
  INTENT_SHOW_PAGE,
} intent_kind_t;

typedef struct {
  intent_kind_t kind;
  int value;           // volume pct, timer seconds, alarm hour*60+minute, face_page_t
  bool handled;        // true → do not send to LLM
} intent_t;

/** Parse STT transcript into a local intent. Case-insensitive English phrases. */
intent_t intent_parse(const char *transcript);

#ifdef __cplusplus
}
#endif
