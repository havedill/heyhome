#include "app_services.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>

#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD ""
#endif

static Preferences s_prefs;

bool wifi_connect_from_secrets(void) {
  if (WiFi.status() == WL_CONNECTED) return true;
  // Lengths only — if pass_len looks short vs what you typed, $ got eaten at build.
  Serial.printf("WiFi ssid_len=%u pass_len=%u\n", (unsigned)strlen(WIFI_SSID),
                (unsigned)strlen(WIFI_PASSWORD));
  if (!WIFI_SSID[0]) {
    Serial.println("WiFi: WIFI_SSID empty (secrets.env not baked in?)");
    return false;
  }
  WiFi.mode(WIFI_STA);
  // Mains powered. Modem sleep adds 25-160 ms per packet and breaks OTA mid-upload.
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.printf("WiFi connecting to %s", WIFI_SSID);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; ++i) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("WiFi failed status=%d\n", (int)WiFi.status());
    return false;
  }
  Serial.print("WiFi OK ");
  Serial.println(WiFi.localIP());
  return true;
}

bool nvs_load_runtime(home_state_t *s) {
  if (!s) return false;
  if (!s_prefs.begin("heyhome", true)) return false;
  s->volume_pct = s_prefs.getUChar("vol", s->volume_pct);
  s->muted = s_prefs.getBool("muted", false);
  s->volume_before_mute = s_prefs.getUChar("volbm", 50);
  s->dnd = s_prefs.getBool("dnd", false);
  s->brightness_pct = s_prefs.getUChar("bright", s->brightness_pct);
  s->use_12h = s_prefs.getBool("h12", true);
  s->home_lat = s_prefs.getFloat("lat", s->home_lat);
  s->home_lon = s_prefs.getFloat("lon", s->home_lon);
  {
    String place = s_prefs.getString("place", s->home_place);
    if (place.length()) {
      strncpy(s->home_place, place.c_str(), sizeof(s->home_place) - 1);
      s->home_place[sizeof(s->home_place) - 1] = 0;
    }
    String tz = s_prefs.getString("tz", s->home_tz);
    if (tz.length()) {
      strncpy(s->home_tz, tz.c_str(), sizeof(s->home_tz) - 1);
      s->home_tz[sizeof(s->home_tz) - 1] = 0;
    }
  }
  for (int i = 0; i < HEY_HOME_MAX_ALARMS; ++i) {
    char k[16];
    snprintf(k, sizeof(k), "a%d_en", i);
    s->alarms[i].enabled = s_prefs.getBool(k, false);
    snprintf(k, sizeof(k), "a%d_h", i);
    s->alarms[i].hour = s_prefs.getUChar(k, 0);
    snprintf(k, sizeof(k), "a%d_m", i);
    s->alarms[i].minute = s_prefs.getUChar(k, 0);
  }
  s_prefs.end();
  return true;
}

bool nvs_save_runtime(const home_state_t *s) {
  if (!s) return false;
  if (!s_prefs.begin("heyhome", false)) return false;
  s_prefs.putUChar("vol", s->volume_pct);
  s_prefs.putBool("muted", s->muted);
  s_prefs.putUChar("volbm", s->volume_before_mute);
  s_prefs.putBool("dnd", s->dnd);
  s_prefs.putUChar("bright", s->brightness_pct);
  s_prefs.putBool("h12", s->use_12h);
  s_prefs.putFloat("lat", s->home_lat);
  s_prefs.putFloat("lon", s->home_lon);
  s_prefs.putString("place", s->home_place);
  s_prefs.putString("tz", s->home_tz);
  for (int i = 0; i < HEY_HOME_MAX_ALARMS; ++i) {
    char k[16];
    snprintf(k, sizeof(k), "a%d_en", i);
    s_prefs.putBool(k, s->alarms[i].enabled);
    snprintf(k, sizeof(k), "a%d_h", i);
    s_prefs.putUChar(k, (uint8_t)s->alarms[i].hour);
    snprintf(k, sizeof(k), "a%d_m", i);
    s_prefs.putUChar(k, (uint8_t)s->alarms[i].minute);
  }
  s_prefs.end();
  return true;
}

#else
bool wifi_connect_from_secrets(void) { return true; }
bool nvs_load_runtime(home_state_t *) { return true; }
bool nvs_save_runtime(const home_state_t *) { return true; }
#endif
