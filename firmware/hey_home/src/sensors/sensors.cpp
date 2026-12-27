#include "app_services.h"
#include "hh_log.h"
#include "pins.h"
#include "config.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_SHT31.h>
#include <DHT.h>

static Adafruit_SHT31 s_sht;
static bool s_sht_ok = false;
static uint8_t s_sht_addr = 0;
static DHT s_dht(pins::DHT_DATA, DHT22);
static bool s_use_dht = false;

static void i2c_scan(void) {
  int n = 0;
  for (uint8_t a = 1; a < 127; ++a) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      HH_LOG("sensor", "I2C device @ 0x%02X", a);
      ++n;
    }
  }
  if (!n) HH_LOG("sensor", "I2C scan: nothing on SDA=%d SCL=%d", pins::I2C_SDA, pins::I2C_SCL);
}

bool sensor_init(void) {
  Wire.begin(pins::I2C_SDA, pins::I2C_SCL);
  Wire.setClock(100000);
  delay(20);
  i2c_scan();

  // SHT31: 0x44 (ADDR low/open) or 0x45 (ADDR to VDD)
  for (uint8_t addr : {(uint8_t)0x44, (uint8_t)0x45}) {
    if (s_sht.begin(addr)) {
      s_sht_ok = true;
      s_sht_addr = addr;
      HH_LOG("sensor", "SHT31 OK @ 0x%02X", addr);
      return true;
    }
  }

  HH_LOG("sensor", "SHT31 missing — DHT fallback on GPIO%d (bench only)", pins::DHT_DATA);
  s_dht.begin();
  s_use_dht = true;
  return true;
}

void sensor_poll(home_state_t *s) {
  if (!s) return;
  if (s_sht_ok) {
    float t = s_sht.readTemperature();
    float h = s_sht.readHumidity();
    if (!isnan(t) && !isnan(h)) {
      s->temp_in_c = t;
      s->rh_in = h;
      if (!s->in_valid)
        HH_LOG("sensor", "indoor live: %.1f C  %.0f%% RH (SHT31 0x%02X)", t, h, s_sht_addr);
      s->in_valid = true;
      return;
    }
    HH_LOG("sensor", "SHT31 read failed");
  }
  if (s_use_dht) {
    float h = s_dht.readHumidity();
    float t = s_dht.readTemperature();
    if (!isnan(t) && !isnan(h)) {
      s->temp_in_c = t;
      s->rh_in = h;
      if (!s->in_valid) HH_LOG("sensor", "indoor live: %.1f C  %.0f%% RH (DHT)", t, h);
      s->in_valid = true;
    }
  }
}

#else
bool sensor_init(void) { return true; }
void sensor_poll(home_state_t *) {}
#endif
