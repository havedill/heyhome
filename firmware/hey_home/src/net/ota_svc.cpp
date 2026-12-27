#include "app_services.h"
#include "hh_log.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <WiFi.h>

#ifndef OTA_PASSWORD
#define OTA_PASSWORD ""
#endif

static bool s_started = false;
static volatile bool s_busy = false;

bool ota_busy(void) { return s_busy; }

void ota_begin(void) {
  if (s_started) return;
  if (WiFi.status() != WL_CONNECTED) {
    HH_LOG("ota", "skip: WiFi not connected");
    return;
  }
  if (!OTA_PASSWORD[0]) {
    HH_LOG("ota", "skip: OTA_PASSWORD empty (set in secrets.env)");
    return;
  }

  ArduinoOTA.setHostname("hey-home");
  ArduinoOTA.setPassword(OTA_PASSWORD);
  // Default 1 s per-chunk receive timeout is shorter than one TCP retransmit; one lost
  // packet aborted uploads mid-transfer ("Broken pipe" on the host).
  ArduinoOTA.setTimeout(10000);

  ArduinoOTA.onStart([]() {
    s_busy = true;
    HH_LOG("ota", "start");
    // HUB75 is a suspected Wi-Fi noise source; panel stays dark until reboot or error.
    display_set_enabled(false);
  });
  ArduinoOTA.onEnd([]() { HH_LOG("ota", "done — reboot"); });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    if (!total) return;
    static unsigned last = 999;
    unsigned pct = progress * 100U / total / 10 * 10;
    if (pct == last) return;
    last = pct;
    HH_LOG("ota", "%u%%", pct);
  });
  ArduinoOTA.onError([](ota_error_t err) {
    s_busy = false;
    HH_LOG("ota", "error %u", (unsigned)err);
    display_set_enabled(true);
    display_splash("OTA", "fail");
  });

  ArduinoOTA.begin();
  s_started = true;
  HH_LOG("ota", "ready hostname=hey-home ip=%s", WiFi.localIP().toString().c_str());
}

void ota_poll(void) {
  // Retry begin if boot-time WiFi wasn't up yet (one-shot skip left OTA dead).
  if (!s_started && WiFi.status() == WL_CONNECTED) ota_begin();
  if (s_started) ArduinoOTA.handle();
}

#else
void ota_begin(void) {}
void ota_poll(void) {}
bool ota_busy(void) { return false; }
#endif
