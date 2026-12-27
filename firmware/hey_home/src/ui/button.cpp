#include "app_services.h"
#include "audio_path.h"
#include "pins.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>

void button_init(void) {
  pinMode(pins::ACTION_BTN, INPUT_PULLUP);
}

void button_poll(home_state_t *s) {
  if (!s) return;
  static bool prev = true;
  static uint32_t last_ms = 0;
  bool up = digitalRead(pins::ACTION_BTN) == HIGH;
  uint32_t now = millis();
  if (prev && !up && (now - last_ms) > 40) {
    last_ms = now;
    // falling edge
    if (s->va == VA_IDLE) {
      if (s->muted) {
        s->muted = false;
        s->volume_pct = s->volume_before_mute ? s->volume_before_mute : 50;
        audio_set_muted(false);
        audio_set_volume_pct(s->volume_pct);
      } else {
        s->volume_before_mute = s->volume_pct;
        s->muted = true;
        audio_set_muted(true);
      }
      nvs_save_runtime(s);
    } else {
      voice_pipeline_cancel(s);
      audio_earcon_stop();
      if (s->alarm_ringing || s->timer_flash) {
        s->alarm_ringing = false;
        s->timer_flash = false;
      }
    }
  }
  prev = up;
}

#else
void button_init(void) {}
void button_poll(home_state_t *) {}
#endif
