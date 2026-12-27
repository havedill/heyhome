#include "app_services.h"
#include "audio_path.h"
#include "config.h"
#include "hh_log.h"
#include "home_state.h"
#include "openai_client.h"
#include "pins.h"
#include "wake_word.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <WiFi.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

SET_LOOP_TASK_STACK_SIZE(12 * 1024);  // wake-word inference runs on the loop task

#ifndef OPENAI_API_KEY
#define OPENAI_API_KEY ""
#endif

static uint32_t s_last_sensor_ms = 0;
static uint32_t s_last_dbg_ms = 0;

// Long TLS/RSS work on core 0 used to starve IDLE0 and panic-reboot (TASK_WDT).
// Keep the timer for logs, but never tear down the panel over a slow fetch.
static void harden_task_wdt(void) {
  esp_task_wdt_config_t cfg = {
      .timeout_ms = 30000,
      .idle_core_mask = (1 << 0) | (1 << 1),
      .trigger_panic = false,
  };
  esp_err_t err = esp_task_wdt_reconfigure(&cfg);
  HH_LOG("boot", "twdt: panic=off timeout=30s err=%d", (int)err);
}

// Weather + news are blocking HTTPS fetches (seconds). Keep them off the render loop.
static void net_task(void *) {
  home_state_t *st = home_state_get();
  uint32_t last_wx = 0, last_nc = 0, last_news = 0, last_alert = 0, last_stk = 0;
  // Rainbow free tier is 10K calls/month: nowcast ~4.5K + forecast ~1.5K.
  constexpr uint32_t wx_ms = 30UL * 60UL * 1000UL;
  constexpr uint32_t nc_ms = 10UL * 60UL * 1000UL;
  constexpr uint32_t alert_ms = HEY_HOME_ALERT_POLL_MIN * 60UL * 1000UL;
  constexpr uint32_t stk_ms = HEY_HOME_STOCK_POLL_MIN * 60UL * 1000UL;
  for (;;) {
    if (ota_busy()) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    // One failure must not kill the task — next cycle retries.
    if (!last_wx || millis() - last_wx >= wx_ms) {
      if (st->home_lat == 0.f && st->home_lon == 0.f && st->home_place[0]) {
        char msg[72];
        weather_set_home(st, st->home_place, msg, sizeof(msg));
      }
      weather_poll(st);
      last_wx = millis();
      vTaskDelay(pdMS_TO_TICKS(1));
    }
    if (!last_nc || millis() - last_nc >= nc_ms) {
      nowcast_poll(st);
      last_nc = millis();
      vTaskDelay(pdMS_TO_TICKS(1));
    }
    if (!last_alert || millis() - last_alert >= alert_ms) {
      alerts_poll(st);
      last_alert = millis();
      vTaskDelay(pdMS_TO_TICKS(1));
    }
    if (!last_stk || millis() - last_stk >= stk_ms) {
      stocks_poll(st);
      last_stk = millis();
      vTaskDelay(pdMS_TO_TICKS(1));
    }
    if (!last_news || millis() - last_news >= HEY_HOME_NEWS_POLL_MIN * 60UL * 1000UL) {
      uint32_t wx_due = last_wx + wx_ms, alert_due = last_alert + alert_ms;
      uint32_t nc_due = last_nc + nc_ms, stk_due = last_stk + stk_ms;
      uint32_t deadline = (int32_t)(wx_due - alert_due) < 0 ? wx_due : alert_due;
      if ((int32_t)(nc_due - deadline) < 0) deadline = nc_due;
      if ((int32_t)(stk_due - deadline) < 0) deadline = stk_due;
      if (news_poll(st, deadline)) last_news = millis();
    }
    vTaskDelay(pdMS_TO_TICKS(5000));
  }
}

void setup() {
  // Hold the amp in shutdown as early as software can; a 10k SD->GND
  // pulldown covers the ROM/bootloader window before this runs.
  pinMode(pins::AMP_SD, OUTPUT);
  digitalWrite(pins::AMP_SD, LOW);
  Serial.begin(115200);
  delay(200);
  Serial.println("Hey Home boot");
  {
    static const char *kReset[] = {"?",     "POWERON", "EXT",   "SW",       "PANIC",   "INT_WDT",
                                   "TASK_WDT", "WDT",  "DEEPSLEEP", "BROWNOUT", "SDIO",    "USB",
                                   "JTAG",  "EFUSE",   "PWR_GLITCH", "CPU_LOCKUP"};
    unsigned r = (unsigned)esp_reset_reason();
    HH_LOG("boot", "reset=%s(%u) chip=%s rev=%d cpu=%uMHz flash=%uMB", r < 16 ? kReset[r] : "?", r,
           ESP.getChipModel(), (int)ESP.getChipRevision(), (unsigned)ESP.getCpuFreqMHz(),
           (unsigned)(ESP.getFlashChipSize() >> 20));
    HH_LOG("boot", "heap=%u psram=%u/%u build=%s %s", (unsigned)ESP.getFreeHeap(),
           (unsigned)ESP.getFreePsram(), (unsigned)ESP.getPsramSize(), __DATE__, __TIME__);
#ifdef HEY_HOME_ENERGY_WAKE
#ifdef HEY_HOME_MWW
    HH_LOG("boot", "wake=microWakeWord 'hey jarvis'");
#else
    HH_LOG("boot", "wake=energy (placeholder)");
#endif
#else
    HH_LOG("boot", "wake=OFF");
#endif
  }
  harden_task_wdt();

  home_state_t *st = home_state_get();
  home_state_init_defaults(st);
  nvs_load_runtime(st);

  display_init();
  display_splash("HEY HOME", "starting...");
  delay(1200);

  display_splash("HEY HOME", "WiFi...");
  if (!wifi_connect_from_secrets()) {
    Serial.println("WiFi failed — clock/weather stay placeholder until connected");
    display_splash("HEY HOME", "no WiFi");
    delay(1000);
  } else {
    Serial.println("WiFi OK");
    ota_begin();
  }
  openai_init(OPENAI_API_KEY);

  // Show the idle face before I2S / net so we can tell if audio breaks the panel.
  clock_init();
  display_render(st);
  delay(1500);

  bool audio_ok = audio_init();
  HH_LOG("boot", "audio_init=%s vol=%u muted=%d", audio_ok ? "OK" : "FAILED", st->volume_pct,
         (int)st->muted);
  audio_set_volume_pct(st->volume_pct);
  audio_set_muted(st->muted);
  sensor_init();
  weather_init();
  news_init();
  button_init();
  voice_pipeline_init();
  wake_word_init();

  sensor_poll(st);
  s_last_sensor_ms = millis();
  display_render(st);
  xTaskCreatePinnedToCore(net_task, "net", 16384, nullptr, 1, nullptr, 0);
}

// Serial debug console: "b 10" panel brightness override, "b auto" release it,
// "v 40" volume, "?" help. Brightness override wins over the night-mode logic.
static int s_dbg_bright = -1;

static void debug_console(home_state_t *st) {
  static char line[24];
  static size_t n = 0;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c != '\n' && c != '\r') {
      if (n + 1 < sizeof(line)) line[n++] = c;
      continue;
    }
    line[n] = 0;
    n = 0;
    if (!line[0]) continue;
    if (line[0] == 'b' && strstr(line, "auto")) {
      s_dbg_bright = -1;
      HH_LOG("dbg", "brightness override off");
    } else if (line[0] == 'b') {
      s_dbg_bright = constrain(atoi(line + 1), 0, 100);
      HH_LOG("dbg", "brightness override = %d%%", s_dbg_bright);
    } else if (line[0] == 'd') {  // "d 0" panel refresh off, "d 1" on
      bool on = atoi(line + 1) != 0;
      display_set_enabled(on);
      HH_LOG("dbg", "panel refresh %s", on ? "ON" : "OFF");
    } else if (line[0] == 'w') {  // "w 0" Wi-Fi radio off (tone test), "w 1" back on
      if (atoi(line + 1)) {
        WiFi.mode(WIFI_STA);
        WiFi.begin();
      } else {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
      }
      HH_LOG("dbg", "wifi mode=%d", (int)WiFi.getMode());
    } else if (line[0] == 'm') {  // "m 0.04 3.5 300" = abs_min mult hold_ms ("m" alone: show)
      float a = 0, m = 0;
      int h = 0;
      sscanf(line + 1, "%f %f %d", &a, &m, &h);
      wake_word_tune(a, m, h);
    } else if (line[0] == 't') {  // "t" = 1 kHz @24k 3 s, "t 440" custom freq
      int f = atoi(line + 1);
      audio_test_tone(f > 0 ? f : 1000, 3000, 24000);
    } else if (line[0] == 'v') {
      st->volume_pct = (uint8_t)constrain(atoi(line + 1), 0, 100);
      audio_set_volume_pct(st->volume_pct);
    } else {
      HH_LOG("dbg", "commands: 'b <0-100>' | 'b auto' | 'v <0-100>' | 't [hz]' tone | 'd 0/1' panel | 'w 0/1' wifi | 'm <abs> <mult> <hold>' wake tune");
    }
  }
}

void loop() {
  home_state_t *st = home_state_get();
  uint32_t now = millis();

  ota_poll();
  debug_console(st);
  clock_update(st);
  clock_apply_night_brightness(st);
  if (s_dbg_bright >= 0) display_set_brightness_pct((uint8_t)s_dbg_bright);
  timers_tick(st);
  alarms_tick(st);
  button_poll(st);
  voice_pipeline_poll(st);

  if (now - s_last_sensor_ms > 15000) {
    sensor_poll(st);
    s_last_sensor_ms = now;
  }

  if (now - s_last_dbg_ms > 5000) {
    s_last_dbg_ms = now;
    Serial.printf("[%7lu] stat: clk=%d %02d:%02d wx=%d in=%d news=%d va=%d vol=%u mute=%d dnd=%d "
                  "heap=%u min=%u psram=%u rssi=%d loopstk=%u\n",
                  (unsigned long)now, st->clock_valid, st->hour, st->minute, st->wx_valid,
                  st->in_valid, st->news_unread, (int)st->va, st->volume_pct, (int)st->muted,
                  (int)st->dnd, (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
                  (unsigned)ESP.getFreePsram(), (int)WiFi.RSSI(),
                  (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  }

  display_render(st);
#ifdef HEY_HOME_ENERGY_WAKE
  // Idle mic reads already pace the loop; another 16 ms drops wake samples.
  delay(voice_pipeline_busy() ? 16 : 1);
#else
  delay(16);
#endif
}

#else
int main() { return 0; }
#endif
