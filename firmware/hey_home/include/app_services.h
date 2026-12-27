#pragma once

#include "home_state.h"
#include "intents.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool wifi_connect_from_secrets(void);
bool nvs_load_runtime(home_state_t *s);
bool nvs_save_runtime(const home_state_t *s);

/** ArduinoOTA over WiFi. Call after WiFi connects; poll from loop. */
void ota_begin(void);
void ota_poll(void);
bool ota_busy(void);  // upload in progress: net_task must stay off the radio

bool display_init(void);
void display_splash(const char *line1, const char *line2);
void display_render(const home_state_t *s);
void display_set_brightness_pct(uint8_t pct);
/** Jump to a face_page_t (display_face.h) and hold it for hold_ms. */
void display_show_page(int page, uint32_t hold_ms);
/** Debug: stop/resume HUB75 refresh DMA (panel blank, rail quiet). */
void display_set_enabled(bool on);

bool sensor_init(void);
void sensor_poll(home_state_t *s);

bool weather_init(void);
/** Rainbow forecast (now / hourly / daily) + Open-Meteo sun and AQI for home. */
void weather_poll(home_state_t *s);
/** Rainbow minute-by-minute precipitation for home. Errors leave the last nowcast alone. */
void nowcast_poll(home_state_t *s);

typedef struct {
  int now;       // nc_rate index of the current minute
  int start;     // minutes until precip; 0 = falling now, -1 = none in the window
  int stop;      // minutes until it ends; -1 = still going at the window end
  uint8_t kind;  // nc_type_t of that event
  uint8_t peak;  // mm/h x10 of that event
} nc_event_t;
/** Next precip event from the nowcast. False when there is no fresh nowcast. */
bool nowcast_event(const home_state_t *s, nc_event_t *ev);
/** Geocode + Open-Meteo forecast for any place. Writes a short Fahrenheit summary. */
bool weather_lookup_place(const char *place, char *out, size_t out_sz);
/** Geocode place, persist as home, refresh panel weather. Writes a short status. */
bool weather_set_home(home_state_t *s, const char *place, char *out, size_t out_sz);

/** NWS active alerts for home lat/lon. Fetch errors leave the last state alone. */
void alerts_poll(home_state_t *s);

/** VOO + VXUS day % and intraday spark. Fetch errors leave the last state alone. */
void stocks_poll(home_state_t *s);

bool clock_init(void);
void clock_update(home_state_t *s);
bool clock_in_quiet_hours(const home_state_t *s);
void clock_apply_night_brightness(home_state_t *s);
/** Apply POSIX TZ or a common US name; persist on s. Writes a short status. */
bool clock_apply_timezone(home_state_t *s, const char *name_or_posix, char *out,
                          size_t out_sz);

bool news_init(void);
/** Fetch at most one feed. False means retry or continue the sweep when idle. */
bool news_poll(home_state_t *s, uint32_t deadline);
bool news_build_brief_prompt(char *out, size_t out_sz);
void news_mark_seen_after_brief(home_state_t *s);
int news_latest_count(void);
const char *news_latest_title(int i);

void timers_tick(home_state_t *s);
bool timers_set_seconds(home_state_t *s, int seconds);
void timers_cancel(home_state_t *s);
int timers_seconds_left(const home_state_t *s);

bool alarms_set(home_state_t *s, int minutes_of_day);
void alarms_cancel(home_state_t *s);
void alarms_snooze(home_state_t *s, int snooze_min);
void alarms_tick(home_state_t *s);

void button_init(void);
void button_poll(home_state_t *s);

/** Apply local intent; may speak via TTS callback path in voice_pipeline. */
bool intent_apply(home_state_t *s, const intent_t *intent, char *spoken_reply,
                  size_t reply_sz);

bool voice_pipeline_init(void);
bool voice_pipeline_busy(void);
void voice_pipeline_on_wake(home_state_t *s);
void voice_pipeline_cancel(home_state_t *s);
void voice_pipeline_poll(home_state_t *s);

#ifdef __cplusplus
}
#endif
