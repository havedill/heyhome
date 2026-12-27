#include "app_services.h"
#include "config.h"
#include "hh_log.h"
#include "net_lock.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef RAINBOW_API_KEY
#define RAINBOW_API_KEY ""
#endif

static const char *cond_name(wx_code_t c) {
  static const char *k[] = {"unknown", "clear", "cloudy", "rain", "snow", "storms", "fog"};
  int i = (int)c;
  if (i < 0 || i > 6) i = 0;
  return k[i];
}

static wx_code_t map_wmo(int code) {
  if (code == 0) return WX_CLEAR;
  if (code <= 3) return WX_CLOUD;
  if (code == 45 || code == 48) return WX_FOG;
  if (code >= 51 && code <= 67) return WX_RAIN;
  if (code >= 71 && code <= 77) return WX_SNOW;
  if (code >= 80 && code <= 82) return WX_RAIN;
  if (code >= 85 && code <= 86) return WX_SNOW;
  if (code >= 95) return WX_STORM;
  return WX_UNKNOWN;
}

// Rainbow WeatherCondition enum (35 names) folded onto the panel's icon set.
static wx_code_t map_rainbow(const char *c) {
  if (!c || !*c || !strcmp(c, "Unknown")) return WX_UNKNOWN;
  if (strstr(c, "Thunder") || strstr(c, "Storm") || strstr(c, "Hail") || strstr(c, "Hurricane"))
    return WX_STORM;
  if (strstr(c, "Snow") || strstr(c, "Flurries") || strstr(c, "Sleet") || strstr(c, "Wintry") ||
      strstr(c, "Blizzard"))
    return WX_SNOW;
  if (strstr(c, "Rain") || strstr(c, "Drizzle") || strstr(c, "Showers")) return WX_RAIN;
  if (strstr(c, "Fog") || strstr(c, "Haze") || strstr(c, "Smoky") || strstr(c, "Dust"))
    return WX_FOG;
  if (strstr(c, "Clear") || !strcmp(c, "Hot") || !strcmp(c, "Frigid")) return WX_CLEAR;
  return WX_CLOUD;  // Cloudy variants, Breezy, Windy
}

static uint8_t clamp_pct(float v) { return (uint8_t)(v < 0 ? 0 : (v > 100 ? 100 : lroundf(v))); }

static void url_encode(const char *in, char *out, size_t out_sz) {
  size_t o = 0;
  for (; *in && o + 4 < out_sz; ++in) {
    unsigned char c = (unsigned char)*in;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out[o++] = (char)c;
    } else if (c == ' ') {
      out[o++] = '%';
      out[o++] = '2';
      out[o++] = '0';
    } else {
      static const char *hex = "0123456789ABCDEF";
      out[o++] = '%';
      out[o++] = hex[c >> 4];
      out[o++] = hex[c & 0xf];
    }
  }
  out[o] = 0;
}

static bool http_get_json(const char *url, JsonDocument &doc, const char *rainbow_key = nullptr,
                          JsonDocument *filter = nullptr) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  if (!http.begin(client, url)) return false;
  http.setTimeout(15000);
  if (rainbow_key) http.addHeader("Ocp-Apim-Subscription-Key", rainbow_key);
  int code = http.GET();
  if (code != 200) {
    HH_LOG("wx", "GET %d %s", code, url);
    if (code > 0) Serial.println(http.getString().substring(0, 200));
    http.end();
    return false;
  }
  // <=25 KB (nowcast) — getString is fine here; news RSS is the WDT-sized payload.
  String body = http.getString();
  http.end();
  DeserializationError err = filter
                                 ? deserializeJson(doc, body, DeserializationOption::Filter(*filter))
                                 : deserializeJson(doc, body);
  if (err) {
    HH_LOG("wx", "json parse fail (%u B)", (unsigned)body.length());
    return false;
  }
  return true;
}

bool weather_init(void) { return true; }

// Rainbow units: Celsius, m/s, percent. No "current" block — hourly[0] is the current hour.
static void rainbow_forecast(home_state_t *s) {
  if (!RAINBOW_API_KEY[0]) {
    HH_LOG("wx", "no RAINBOW_API_KEY — forecast skipped");
    return;
  }
  char url[160];
  snprintf(url, sizeof(url),
           "https://api.rainbow.ai/weather/v1/forecast/%.4f/%.4f"
           "?forecast_days=%d&forecast_hours=%d&day_start_hour=0",
           (double)s->home_lon, (double)s->home_lat, HEY_HOME_FC_DAYS, HEY_HOME_HR_N);
  JsonDocument doc;
  if (!http_get_json(url, doc, RAINBOW_API_KEY)) return;

  JsonArray hr = doc["timelines"]["hourly"];
  if (hr.size() > 0) {
    s->temp_out_c = hr[0]["temperature"].as<float>();
    s->wx_code = map_rainbow(hr[0]["condition"].as<const char *>());
    s->wind_kmh = hr[0]["windSpeed"].as<float>() * 3.6f;
    s->gust_kmh = hr[0]["windGust"].as<float>() * 3.6f;
    s->feels_c = hr[0]["feelsLikeTemperature"].as<float>();
    s->wx_valid = true;
    s->wx_ts_ms = (int64_t)millis();
  }

  JsonArray day = doc["timelines"]["daily"];
  if (day.size() >= (size_t)HEY_HOME_FC_DAYS) {
    for (int i = 0; i < HEY_HOME_FC_DAYS; ++i) {
      s->fc_high_c[i] = day[i]["temperatureMax"].as<float>();
      s->fc_code[i] = map_rainbow(day[i]["condition"].as<const char *>());
      s->fc_precip_pct[i] = clamp_pct(day[i]["precipitationChance"] | 0.0f);
    }
    s->fc_valid = true;
  }

  if (hr.size() >= (size_t)HEY_HOME_HR_N) {
    char line[HEY_HOME_HR_N * 9 + 1];
    size_t o = 0;
    for (int i = 0; i < HEY_HOME_HR_N; ++i) {
      s->hr_temp_c[i] = hr[i]["temperature"].as<float>();
      s->hr_pop[i] = clamp_pct(hr[i]["precipitationChance"] | 0.0f);
      o += (size_t)snprintf(line + o, sizeof(line) - o, " %.0f/%d",
                            (double)(s->hr_temp_c[i] * 9.0f / 5.0f + 32.0f), s->hr_pop[i]);
      if (o >= sizeof(line)) o = sizeof(line) - 1;
    }
    s->hr_valid = true;
    HH_LOG("wx", "12h F/pop:%s", line);
  }
}

void weather_poll(home_state_t *s) {
  if (!s) return;
  if (s->home_lat == 0.f && s->home_lon == 0.f) return;
  NetLock lock("weather");
  rainbow_forecast(s);

  // Sun + UV stay on Open-Meteo: Rainbow has no sunrise/sunset.
  char url[400];
  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&daily=sunrise,sunset,uv_index_max&forecast_days=1&timezone=auto",
           (double)s->home_lat, (double)s->home_lon);
  JsonDocument doc;
  if (http_get_json(url, doc)) {
    // Local ISO "2026-12-18T07:15" → minutes from midnight
    const char *rise = doc["daily"]["sunrise"][0] | "";
    const char *set = doc["daily"]["sunset"][0] | "";
    if (strlen(rise) >= 16 && strlen(set) >= 16) {
      s->sun_rise_min = (int16_t)(atoi(rise + 11) * 60 + atoi(rise + 14));
      s->sun_set_min = (int16_t)(atoi(set + 11) * 60 + atoi(set + 14));
      s->uv_max = doc["daily"]["uv_index_max"][0] | 0.0f;
      s->sun_valid = true;
      HH_LOG("wx", "sun %02d:%02d-%02d:%02d uv=%.1f", s->sun_rise_min / 60, s->sun_rise_min % 60,
             s->sun_set_min / 60, s->sun_set_min % 60, (double)s->uv_max);
    }
  }

  // Separate Open-Meteo air-quality endpoint (US AQI).
  snprintf(url, sizeof(url),
           "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=%.4f&longitude=%.4f"
           "&current=us_aqi",
           (double)s->home_lat, (double)s->home_lon);
  JsonDocument aq;
  if (http_get_json(url, aq) && !aq["current"]["us_aqi"].isNull()) {
    s->us_aqi = aq["current"]["us_aqi"].as<int>();
    s->aqi_valid = true;
    HH_LOG("wx", "wind=%.0f km/h aqi=%d", (double)s->wind_kmh, s->us_aqi);
  } else {
    s->aqi_valid = false;
    HH_LOG("wx", "wind=%.0f km/h aqi=?", (double)s->wind_kmh);
  }
}

void nowcast_poll(home_state_t *s) {
  if (!s || !RAINBOW_API_KEY[0]) return;
  if (s->home_lat == 0.f && s->home_lon == 0.f) return;
  char url[128];
  snprintf(url, sizeof(url), "https://api.rainbow.ai/nowcast/v1/precip-global/%.4f/%.4f",
           (double)s->home_lon, (double)s->home_lat);
  // [0] applies to every element; drops timestampEnd + summary (~25 KB body).
  JsonDocument filter;
  filter["forecast"][0]["timestampBegin"] = true;
  filter["forecast"][0]["precipRate"] = true;
  filter["forecast"][0]["precipType"] = true;

  NetLock lock("nowcast");
  JsonDocument doc;
  if (!http_get_json(url, doc, RAINBOW_API_KEY, &filter)) return;
  JsonArray f = doc["forecast"];
  if (f.size() == 0) return;

  // Minutes missing from the response stay 0 (dry).
  uint8_t rate[HEY_HOME_NC_MIN] = {0}, type[HEY_HOME_NC_MIN] = {0};
  const int64_t t0 = f[0]["timestampBegin"].as<int64_t>();
  int wet = 0, peak = 0;
  for (JsonObject e : f) {
    int64_t i = (e["timestampBegin"].as<int64_t>() - t0) / 60;
    if (i < 0 || i >= HEY_HOME_NC_MIN) continue;
    int r = (int)lroundf((e["precipRate"] | 0.0f) * 10.0f);
    if (r <= 0) continue;
    if (r > 255) r = 255;
    const char *t = e["precipType"] | "";
    rate[i] = (uint8_t)r;
    type[i] = !strcmp(t, "snow") ? NC_SNOW : !strcmp(t, "mixed") ? NC_MIXED : NC_RAIN;
    ++wet;
    if (r > peak) peak = r;
  }
  memcpy(s->nc_rate, rate, sizeof(rate));
  memcpy(s->nc_type, type, sizeof(type));
  s->nc_t0 = t0;
  s->nc_valid = true;
  HH_LOG("wx", "nowcast %u min, wet %d/%d peak %.1f mm/h", (unsigned)f.size(), wet,
         HEY_HOME_NC_MIN, peak / 10.0);
}

bool nowcast_event(const home_state_t *s, nc_event_t *ev) {
  if (!s || !ev || !s->nc_valid) return false;
  time_t t = time(nullptr);
  if (t < 1700000000) return false;  // SNTP not synced yet
  int64_t off = ((int64_t)t - s->nc_t0) / 60;
  if (off < 0) off = 0;
  if (off > 30) return false;  // three missed 10-min polls: too stale to trust
  ev->now = (int)off;
  ev->start = ev->stop = -1;
  ev->kind = NC_NONE;
  ev->peak = 0;
  for (int i = ev->now; i < HEY_HOME_NC_MIN; ++i) {
    uint8_t r = s->nc_rate[i];
    if (ev->start < 0) {
      if (!r) continue;
      ev->start = i - ev->now;
    } else if (!r) {
      ev->stop = i - ev->now;
      break;
    }
    if (r > ev->peak) {
      ev->peak = r;
      ev->kind = s->nc_type[i];
    }
  }
  return true;
}

bool weather_lookup_place(const char *place, char *out, size_t out_sz) {
  if (!place || !*place || !out || out_sz < 32) return false;
  out[0] = 0;

  char enc[96];
  url_encode(place, enc, sizeof(enc));

  char url[220];
  snprintf(url, sizeof(url),
           "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=1&language=en&format=json",
           enc);

  NetLock lock("wx_lookup");
  JsonDocument geo;
  if (!http_get_json(url, geo)) {
    snprintf(out, out_sz, "Geocoding failed for \"%s\".", place);
    return false;
  }
  JsonObject r = geo["results"][0];
  if (r.isNull()) {
    snprintf(out, out_sz, "No place found matching \"%s\".", place);
    return false;
  }
  float lat = r["latitude"].as<float>();
  float lon = r["longitude"].as<float>();
  const char *name = r["name"] | place;
  const char *admin1 = r["admin1"] | "";
  const char *cc = r["country_code"] | "";

  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,weather_code"
           "&daily=temperature_2m_max,weather_code"
           "&forecast_days=%d&timezone=auto&temperature_unit=fahrenheit",
           (double)lat, (double)lon, HEY_HOME_FC_DAYS);

  JsonDocument fx;
  if (!http_get_json(url, fx)) {
    snprintf(out, out_sz, "Forecast fetch failed for %s.", name);
    return false;
  }

  float now_f = fx["current"]["temperature_2m"].as<float>();
  wx_code_t now_c = map_wmo(fx["current"]["weather_code"].as<int>());
  JsonArray highs = fx["daily"]["temperature_2m_max"];
  JsonArray codes = fx["daily"]["weather_code"];
  static const char *kDay[] = {"today", "tomorrow", "in 2 days", "in 3 days", "in 4 days"};

  size_t n = (size_t)snprintf(out, out_sz, "%s%s%s%s%s: now %.0f F, %s. Highs:", name,
                              admin1[0] ? ", " : "", admin1, cc[0] ? " " : "", cc, (double)now_f,
                              cond_name(now_c));
  for (int i = 0; i < HEY_HOME_FC_DAYS && i < 5 && n < out_sz; ++i) {
    float hi = highs[i].as<float>();
    wx_code_t c = map_wmo(codes[i].as<int>());
    n += (size_t)snprintf(out + n, out_sz - n, " %s %.0f F %s;", kDay[i], (double)hi, cond_name(c));
  }
  HH_LOG("wx", "lookup \"%s\" -> %s", place, out);
  return true;
}

bool weather_set_home(home_state_t *s, const char *place, char *out, size_t out_sz) {
  if (!s || !place || !*place || !out || out_sz < 32) return false;
  out[0] = 0;

  char enc[96];
  url_encode(place, enc, sizeof(enc));

  char url[220];
  snprintf(url, sizeof(url),
           "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=1&language=en&format=json",
           enc);

  NetLock lock("wx_home");
  JsonDocument geo;
  if (!http_get_json(url, geo)) {
    snprintf(out, out_sz, "Geocoding failed for \"%s\".", place);
    return false;
  }
  JsonObject r = geo["results"][0];
  if (r.isNull()) {
    snprintf(out, out_sz, "No place found matching \"%s\".", place);
    return false;
  }
  float lat = r["latitude"].as<float>();
  float lon = r["longitude"].as<float>();
  const char *name = r["name"] | place;
  const char *admin1 = r["admin1"] | "";
  const char *cc = r["country_code"] | "";

  char label[64];
  snprintf(label, sizeof(label), "%s%s%s%s%s", name, admin1[0] ? ", " : "", admin1,
           cc[0] ? " " : "", cc);
  s->home_lat = lat;
  s->home_lon = lon;
  strncpy(s->home_place, label, sizeof(s->home_place) - 1);
  s->home_place[sizeof(s->home_place) - 1] = 0;
  nvs_save_runtime(s);
  HH_LOG("wx", "home -> %s (%.4f,%.4f)", s->home_place, (double)lat, (double)lon);
  // Recursive NetLock: refresh panel weather for the new coords.
  s->nc_valid = false;
  weather_poll(s);
  nowcast_poll(s);
  snprintf(out, out_sz, "Home set to %s.", s->home_place);
  return true;
}

#else
bool weather_init(void) { return true; }
void weather_poll(home_state_t *) {}
void nowcast_poll(home_state_t *) {}
bool nowcast_event(const home_state_t *, nc_event_t *) { return false; }
bool weather_lookup_place(const char *, char *out, size_t out_sz) {
  if (out && out_sz) out[0] = 0;
  return false;
}
bool weather_set_home(home_state_t *, const char *, char *out, size_t out_sz) {
  if (out && out_sz) out[0] = 0;
  return false;
}
#endif
