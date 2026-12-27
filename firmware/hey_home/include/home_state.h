#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  VA_IDLE = 0,
  VA_LISTEN,
  VA_THINK,
  VA_SPEAK,
  VA_BARGE,
} va_state_t;

typedef enum {
  WX_UNKNOWN = 0,
  WX_CLEAR,
  WX_CLOUD,
  WX_RAIN,
  WX_SNOW,
  WX_STORM,
  WX_FOG,
} wx_code_t;

typedef enum {
  NC_NONE = 0,
  NC_RAIN,
  NC_SNOW,
  NC_MIXED,
} nc_type_t;

#ifndef HEY_HOME_FC_DAYS
#define HEY_HOME_FC_DAYS 5
#endif

#define HEY_HOME_HR_N 12
#define HEY_HOME_NC_MIN 240  // minutes of Rainbow nowcast (the full 4 h it sends)
#define HEY_HOME_STK_N 32    // sparkline samples per ticker
#define HEY_HOME_MAX_TIMERS 3
#define HEY_HOME_MAX_ALARMS 4
#define HEY_HOME_GUID_LEN 48
#define HEY_HOME_SEEN_GUIDS 32

typedef struct {
  int64_t fire_ms;   // millis() deadline; 0 = empty
  char label[24];
} timer_slot_t;

typedef struct {
  int hour;    // 0-23
  int minute;  // 0-59
  bool enabled;
  bool fired_today;
} alarm_slot_t;

typedef struct {
  // Weather / indoor
  float temp_in_c;
  float rh_in;
  bool in_valid;
  float temp_out_c;
  wx_code_t wx_code;
  bool wx_valid;
  int64_t wx_ts_ms;
  float wind_kmh;   // Rainbow hourly windSpeed, current hour
  float gust_kmh;   // Rainbow hourly windGust, current hour
  float feels_c;    // Rainbow hourly feelsLikeTemperature, current hour
  int us_aqi;       // US AQI; valid when aqi_valid
  bool aqi_valid;

  // 5-day forecast (daily highs + condition + precip chance)
  float fc_high_c[HEY_HOME_FC_DAYS];
  wx_code_t fc_code[HEY_HOME_FC_DAYS];
  uint8_t fc_precip_pct[HEY_HOME_FC_DAYS];  // 0-100
  bool fc_valid;

  // Next 12 hours (Rainbow hourly, starting at the current hour)
  float hr_temp_c[HEY_HOME_HR_N];
  uint8_t hr_pop[HEY_HOME_HR_N];  // 0-100
  bool hr_valid;

  // Rainbow nowcast, one slot per minute; slot i starts at nc_t0 + 60 * i
  uint8_t nc_rate[HEY_HOME_NC_MIN];  // mm/h x10, saturates at 255
  uint8_t nc_type[HEY_HOME_NC_MIN];  // nc_type_t
  int64_t nc_t0;                     // epoch seconds
  bool nc_valid;

  // Today's sun + UV (local minutes from midnight)
  int16_t sun_rise_min;
  int16_t sun_set_min;
  float uv_max;
  bool sun_valid;

  // NWS active alert (most severe, Moderate+)
  bool alert_active;
  uint8_t alert_sev;  // 1 minor .. 4 extreme
  char alert_event[48];

  // Home place (panel weather + voice context); defaults from HEY_HOME_*
  float home_lat;
  float home_lon;
  char home_place[64];
  char home_tz[48];  // POSIX TZ string

  // Audio
  uint8_t volume_pct;          // 0-100
  bool muted;
  uint8_t volume_before_mute;

  // Display / DND
  uint8_t brightness_pct;      // 0-100 effective
  bool dnd;
  bool night_override;         // voice night/bright until quiet-hours boundary
  int quiet_start_min;         // minutes from midnight
  int quiet_end_min;
  uint8_t night_brightness_pct;
  bool use_12h;

  // Clock (local wall)
  int hour;
  int minute;
  int second;
  int wday;  // 0=Sun .. 6=Sat
  bool clock_valid;

  // Timers / alarms
  timer_slot_t timers[HEY_HOME_MAX_TIMERS];
  alarm_slot_t alarms[HEY_HOME_MAX_ALARMS];
  bool timer_flash;
  bool alarm_ringing;

  // News
  bool news_unread;

  // VOO [0] / VXUS [1] day change. cpct and line are percent × 100 (78 = +0.78%).
  int16_t stk_cpct[2];
  int16_t stk_line[2][HEY_HOME_STK_N];
  uint8_t stk_n[2];
  bool stk_valid;

  // VA
  volatile va_state_t va;
} home_state_t;

home_state_t *home_state_get(void);
void home_state_init_defaults(home_state_t *s);
void home_state_set_va(va_state_t va);

#ifdef __cplusplus
}
#endif
