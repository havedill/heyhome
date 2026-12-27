#include "app_services.h"
#include "hh_log.h"
#include "net_lock.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int16_t to_cpct(float pct) {
  int v = (int)lroundf(pct * 100.0f);
  if (v > 32767) v = 32767;
  if (v < -32768) v = -32768;
  return (int16_t)v;
}

static void fill_line(JsonArray closes, float prev, int16_t *out, uint8_t *n_out) {
  float tmp[96];
  int n = 0;
  for (JsonVariant v : closes) {
    if (v.isNull()) continue;
    if (n < 96) tmp[n++] = v.as<float>();
  }
  if (n < 2 || prev <= 0.0f) {
    *n_out = 0;
    return;
  }
  int m = n < HEY_HOME_STK_N ? n : HEY_HOME_STK_N;
  for (int i = 0; i < m; ++i) {
    int j = i * (n - 1) / (m - 1);
    out[i] = to_cpct((tmp[j] - prev) / prev * 100.0f);
  }
  *n_out = (uint8_t)m;
}

void stocks_poll(home_state_t *s) {
  if (!s) return;

  String body;
  int code;
  {
    NetLock lock("stocks");
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    if (!http.begin(client,
                    "https://query1.finance.yahoo.com/v7/finance/spark"
                    "?symbols=VOO,VXUS&range=1d&interval=5m"))
      return;
    http.setTimeout(15000);
    http.useHTTP10(true);
    http.setUserAgent("HeyHome/1.0 (ESP32 home display)");
    code = http.GET();
    if (code == 200 && !http_read_body_yielding(http, body, 20000, 16 * 1024)) code = -1;
    http.end();
  }
  if (code != 200) {
    HH_LOG("stk", "GET %d", code);
    return;
  }

  JsonDocument filter;
  filter["spark"]["result"][0]["symbol"] = true;
  filter["spark"]["result"][0]["response"][0]["meta"]["regularMarketChangePercent"] = true;
  filter["spark"]["result"][0]["response"][0]["meta"]["regularMarketPrice"] = true;
  filter["spark"]["result"][0]["response"][0]["meta"]["previousClose"] = true;
  filter["spark"]["result"][0]["response"][0]["meta"]["chartPreviousClose"] = true;
  filter["spark"]["result"][0]["response"][0]["indicators"]["quote"][0]["close"] = true;
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(filter));
  if (err) {
    HH_LOG("stk", "json %s (%u B)", err.c_str(), (unsigned)body.length());
    return;
  }

  bool got[2] = {};
  for (JsonObject row : doc["spark"]["result"].as<JsonArray>()) {
    const char *sym = row["symbol"] | "";
    int i = !strcmp(sym, "VOO") ? 0 : !strcmp(sym, "VXUS") ? 1 : -1;
    if (i < 0) continue;
    JsonObject resp = row["response"][0];
    JsonObject meta = resp["meta"];
    float prev = meta["previousClose"] | 0.0f;
    if (prev <= 0.0f) prev = meta["chartPreviousClose"] | 0.0f;
    float px = meta["regularMarketPrice"] | 0.0f;
    float pct;
    if (!meta["regularMarketChangePercent"].isNull()) {
      pct = meta["regularMarketChangePercent"].as<float>();
    } else if (prev > 0.0f && px > 0.0f) {
      pct = (px - prev) / prev * 100.0f;
    } else {
      continue;
    }
    s->stk_cpct[i] = to_cpct(pct);
    fill_line(resp["indicators"]["quote"][0]["close"].as<JsonArray>(), prev, s->stk_line[i],
              &s->stk_n[i]);
    got[i] = true;
  }
  if (got[0] && got[1]) {
    s->stk_valid = true;
    HH_LOG("stk", "VOO %+.2f%% VXUS %+.2f%%", s->stk_cpct[0] / 100.0, s->stk_cpct[1] / 100.0);
  }
}

#else
void stocks_poll(home_state_t *) {}
#endif
