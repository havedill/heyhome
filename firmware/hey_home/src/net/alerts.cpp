#include "app_services.h"
#include "hh_log.h"
#include "net_lock.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <stdio.h>
#include <string.h>

static uint8_t sev_rank(const char *sev) {
  if (!strcmp(sev, "Extreme")) return 4;
  if (!strcmp(sev, "Severe")) return 3;
  if (!strcmp(sev, "Moderate")) return 2;
  if (!strcmp(sev, "Minor")) return 1;
  return 0;
}

void alerts_poll(home_state_t *s) {
  if (!s) return;
  if (s->home_lat == 0.f && s->home_lon == 0.f) return;
  char url[128];
  snprintf(url, sizeof(url), "https://api.weather.gov/alerts/active?point=%.4f,%.4f",
           (double)s->home_lat, (double)s->home_lon);

  String body;
  int code;
  {
    NetLock lock("alerts");
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    if (!http.begin(client, url)) return;
    http.setTimeout(15000);
    http.useHTTP10(true);  // no chunked framing in the body we read raw
    http.setUserAgent("HeyHome/1.0 (ESP32 home display)");  // NWS rejects requests without one
    http.addHeader("Accept", "application/geo+json");
    code = http.GET();
    if (code == 200 && !http_read_body_yielding(http, body)) code = -1;
    http.end();
  }
  if (code == 404) {  // point outside NWS coverage
    s->alert_active = false;
    return;
  }
  if (code != 200) {
    HH_LOG("alert", "GET %d", code);
    return;  // keep last state; a blip must not clear a real warning
  }

  // Descriptions are kilobytes each; keep only what the panel shows.
  JsonDocument filter;
  filter["features"][0]["properties"]["event"] = true;
  filter["features"][0]["properties"]["severity"] = true;
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(filter));
  if (err) {
    HH_LOG("alert", "json %s (%u B)", err.c_str(), (unsigned)body.length());
    return;
  }

  uint8_t best = 0;
  const char *event = "";
  for (JsonObject f : doc["features"].as<JsonArray>()) {
    const char *sev = f["properties"]["severity"] | "";
    uint8_t r = sev_rank(sev);
    if (r > best) {
      best = r;
      event = f["properties"]["event"] | "Weather alert";
    }
  }
  if (best >= 2) {
    strncpy(s->alert_event, event, sizeof(s->alert_event) - 1);
    s->alert_event[sizeof(s->alert_event) - 1] = 0;
    s->alert_sev = best;
    s->alert_active = true;
    HH_LOG("alert", "%s (sev %u)", s->alert_event, (unsigned)best);
  } else {
    if (s->alert_active) HH_LOG("alert", "cleared");
    s->alert_active = false;
  }
}

#else
void alerts_poll(home_state_t *) {}
#endif
