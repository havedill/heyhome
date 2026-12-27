#include "app_services.h"
#include "audio_path.h"
#include "config.h"
#include "hh_log.h"
#include "intents.h"
#include "net_lock.h"
#include "openai_client.h"
#include "openai_realtime.h"
#include "wake_word.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <ctype.h>
#include <math.h>
#include <string.h>
#include <time.h>

static constexpr int kRate = 16000;
static constexpr size_t kMaxUtterance = kRate * 6;  // 6 s
static int16_t *s_utt = nullptr;
static volatile bool s_busy = false;
static QueueHandle_t s_wake_q = nullptr;

// Whole-sentence TTS buffer (PSRAM). Playing only after the download finishes
// means network jitter can never starve the speaker mid-word.
static constexpr int kTtsRate = 24000;
static constexpr size_t kTtsMaxSamples = (size_t)kTtsRate * 30;  // 30 s hard cap
static int16_t *s_tts = nullptr;
static size_t s_tts_n = 0;

// Mic pre-roll: always-on ring of the last 2 s while idle, so the words spoken
// before the wake detector fires are not lost.
static constexpr size_t kRingSamples = kRate * 2;
static int16_t *s_ring = nullptr;
static size_t s_ring_w = 0;  // total samples ever written
static size_t s_preroll = 0;

static void tts_pcm_cb(const int16_t *samples, size_t count, void *) {
  size_t room = kTtsMaxSamples - s_tts_n;
  if (count > room) count = room;
  memcpy(s_tts + s_tts_n, samples, count * sizeof(int16_t));
  s_tts_n += count;
}

static void speak_text(home_state_t *s, const char *text) {
  if (!text || !*text) return;
  // Stay THINK while TTS downloads — SPEAK only when the amp actually plays.
  home_state_set_va(VA_THINK);
  audio_earcon_speak();
  s_tts_n = 0;
  bool ok = openai_tts_pcm16(text, tts_pcm_cb, nullptr);
  HH_LOG("voice", "tts buffered %u samples (%ums) ok=%d", (unsigned)s_tts_n,
         (unsigned)(s_tts_n / (kTtsRate / 1000)), (int)ok);
  if (ok && s_tts_n) {
    home_state_set_va(VA_SPEAK);
    audio_play_stream(s_tts, s_tts_n, kTtsRate);
  }
  audio_play_stream_end();
  home_state_set_va(VA_IDLE);
  (void)s;
}

// Collect the whole reply first. The chat TLS connection must be CLOSED before
// the TTS request opens its own: two live sessions need ~80 KB of internal heap
// and TTS died with "SSL - Memory allocation failed". One TTS request for the
// whole reply also removes the gap (and extra 1.3 s round trip) between sentences.
struct ChatAcc {
  char buf[1024];
  size_t n;
};

static void chat_token_cb(const char *token, void *user) {
  ChatAcc *acc = (ChatAcc *)user;
  for (const char *p = token; *p; ++p)
    if (acc->n + 1 < sizeof(acc->buf)) acc->buf[acc->n++] = *p;
}

static void chat_and_speak(home_state_t *s, const char *sys_prompt, const char *user_text) {
  ChatAcc acc{};
  bool ok = openai_chat_stream(sys_prompt, user_text, chat_token_cb, &acc);  // returns closed
  acc.buf[acc.n] = 0;
  HH_LOG("voice", "reply (%u chars, ok=%d): \"%s\"", (unsigned)acc.n, (int)ok, acc.buf);
  if (acc.n) speak_text(s, acc.buf);
  else speak_text(s, "Sorry, I couldn't get an answer right now.");
}

// Home context goes in the SYSTEM prompt; the user's exact words stay the user
// message. The model sees real time, weather, forecast and indoor readings and
// uses them only when the question calls for it.
static void build_system_prompt(const home_state_t *s, char *out, size_t out_sz) {
  static const char *kCond[] = {"unknown", "clear", "cloudy", "rain", "snow", "storms", "fog"};
  static const char *kDay[] = {"today", "tomorrow", "in 2 days", "in 3 days", "in 4 days"};
  const char *place = s->home_place[0] ? s->home_place : HEY_HOME_PLACE;
  size_t n = (size_t)snprintf(
      out, out_sz,
      "%s Home is %s. To change volume, home location, or timezone when asked, "
      "call set_volume, set_home, or set_timezone. Panel snapshot below is Rainbow "
      "weather for home: temp, rough condition, daily highs, and a radar nowcast of "
      "precipitation for the next 4 hours, which is authoritative for rain or snow "
      "at home soon — never invent amounts or hourly detail beyond it. For "
      "accumulation, hourly forecast, alerts, named places, or any weather beyond "
      "that snapshot, use web search (include the place name). For current events, "
      "scores, news, or other live facts, use web search. Answer timeless questions "
      "from general knowledge. Panel snapshot: ",
      HEY_HOME_SYSTEM_PROMPT, place);
  if (s->clock_valid) {
    time_t now = time(nullptr);
    struct tm ti;
    char date[40] = "";
    localtime_r(&now, &ti);
    strftime(date, sizeof(date), "%A, %B %d, %Y", &ti);
    int h12 = s->hour % 12 ? s->hour % 12 : 12;
    n += (size_t)snprintf(out + n, out_sz - n, "Today is %s. Local time %d:%02d %s. ", date,
                          h12, s->minute, s->hour < 12 ? "AM" : "PM");
  }
  if (s->wx_valid && n < out_sz)
    n += (size_t)snprintf(out + n, out_sz - n,
                          "Outside now %.0f F (feels like %.0f F), %s, gusts %.0f mph. ",
                          s->temp_out_c * 9.0 / 5.0 + 32.0, s->feels_c * 9.0 / 5.0 + 32.0,
                          kCond[(int)s->wx_code], s->gust_kmh / 1.609);
  if (s->fc_valid && n < out_sz) {
    n += (size_t)snprintf(out + n, out_sz - n, "Forecast highs: ");
    for (int i = 0; i < HEY_HOME_FC_DAYS && i < 5 && n < out_sz; ++i)
      n += (size_t)snprintf(out + n, out_sz - n, "%s %.0f F %s; ", kDay[i],
                            s->fc_high_c[i] * 9.0 / 5.0 + 32.0, kCond[(int)s->fc_code[i]]);
  }
  nc_event_t ev;
  if (nowcast_event(s, &ev) && n < out_sz) {
    static const char *kKind[] = {"precipitation", "rain", "snow", "mixed rain and snow"};
    const char *k = kKind[ev.kind];
    double peak = ev.peak / 10.0;
    if (ev.start < 0)
      n += (size_t)snprintf(out + n, out_sz - n, "Nowcast: no precipitation in the next 4 hours. ");
    else if (ev.start == 0 && ev.stop < 0)
      n += (size_t)snprintf(out + n, out_sz - n,
                            "Nowcast: %s falling now (peak %.1f mm/h), not ending within 4 hours. ",
                            k, peak);
    else if (ev.start == 0)
      n += (size_t)snprintf(out + n, out_sz - n,
                            "Nowcast: %s falling now (peak %.1f mm/h), ending in about %d min. ", k,
                            peak, ev.stop);
    else if (ev.stop < 0)
      n += (size_t)snprintf(out + n, out_sz - n,
                            "Nowcast: %s starting in about %d min (peak %.1f mm/h). ", k, ev.start,
                            peak);
    else
      n += (size_t)snprintf(out + n, out_sz - n,
                            "Nowcast: %s starting in about %d min, lasting about %d min "
                            "(peak %.1f mm/h). ",
                            k, ev.start, ev.stop - ev.start, peak);
  }
  if (s->in_valid && n < out_sz)
    snprintf(out + n, out_sz - n, "Inside %.0f F, %.0f%% humidity.", s->temp_in_c * 9.0 / 5.0 + 32.0,
             s->rh_in);
}

static void handle_utterance(home_state_t *s, const char *text) {
  intent_t intent = intent_parse(text);
  char reply[256];
  char sys_prompt[1536];
  build_system_prompt(s, sys_prompt, sizeof(sys_prompt));
  // Questions (time, weather, indoor) go to the model verbatim with context.
  // Only commands that must be exact (volume, timers, alarms, DND...) stay local.
  if (intent.handled && (intent.kind == INTENT_LOCAL_QUERY_WEATHER ||
                         intent.kind == INTENT_LOCAL_QUERY_INDOOR ||
                         intent.kind == INTENT_LOCAL_QUERY_TIME)) {
    HH_LOG("voice", "question -> LLM with home context (verbatim)");
    intent.handled = false;
  }
  if (intent.handled) {
    if (intent.kind == INTENT_NEWS_BRIEF) {
      char prompt[2048];
      if (!news_build_brief_prompt(prompt, sizeof(prompt))) {
        speak_text(s, "I don't have headlines right now.");
        return;
      }
      home_state_set_va(VA_THINK);
      audio_earcon_think();
      chat_and_speak(s, HEY_HOME_SYSTEM_PROMPT, prompt);
      news_mark_seen_after_brief(s);
      home_state_set_va(VA_IDLE);
      return;
    }
    if (intent_apply(s, &intent, reply, sizeof(reply))) {
      if (reply[0]) speak_text(s, reply);
      return;
    }
  }

  home_state_set_va(VA_THINK);
  audio_earcon_think();
  chat_and_speak(s, sys_prompt, text);
  home_state_set_va(VA_IDLE);
}

static constexpr const char *kSorry = "Sorry, I didn't catch that. Could you say it again?";

// Empty, tiny, or mostly non-ASCII = noise or a mis-detected language: ask again.
static bool transcript_unintelligible(const char *text) {
  size_t len = strlen(text), ascii = 0, alpha = 0;
  for (size_t i = 0; i < len; ++i) {
    unsigned char c = (unsigned char)text[i];
    if (c < 128) ascii++;
    if (isalpha(c)) alpha++;
  }
  if (alpha < 2 || ascii * 10 < len * 8) {
    HH_LOG("voice", "unintelligible transcript (len=%u ascii=%u alpha=%u) - asking to repeat",
           (unsigned)len, (unsigned)ascii, (unsigned)alpha);
    return true;
  }
  return false;
}

// "Jarvis." / "Hey, Jarvis!" - the tail of the wake phrase, not a question.
static bool transcript_is_wake(const char *text) {
  char w[16];
  size_t n = 0;
  for (const char *p = text; *p; ++p) {
    if (!isalpha((unsigned char)*p)) continue;
    if (n + 1 >= sizeof(w)) return false;
    w[n++] = (char)tolower((unsigned char)*p);
  }
  w[n] = 0;
  return !strcmp(w, "jarvis") || !strcmp(w, "heyjarvis") || !strcmp(w, "hey");
}

static void run_listen_session(home_state_t *s, bool earcon) {
  if (!s || !s_utt) return;
  if (!earcon || (s->dnd && s->va == VA_IDLE)) {
    // skip ready blip in DND (or when a realtime attempt already played it)
  } else {
    audio_earcon_listen();
  }
  home_state_set_va(VA_LISTEN);
  audio_mic_start();

  size_t got = s_preroll;  // pre-roll already copied into s_utt by on_wake
  int silence_ms = 0;
  int voiced = s_preroll ? 400 : 0;  // the wake trigger itself proved speech
  float peak_rms = 0;
  const char *why = "max length";
  uint32_t t_listen = millis();
  while (got < kMaxUtterance) {
    size_t n = audio_mic_read(s_utt + got, 512);
    if (!n) {
      delay(5);
      if (millis() - t_listen > 10000) {
        why = "mic read timeout (no samples)";
        break;
      }
      continue;
    }
    // DC-remove per block (INMP441 offset), same as the wake detector.
    double sum = 0;
    for (size_t i = 0; i < n; ++i) sum += s_utt[got + i];
    float mean = (float)(sum / n);
    double acc = 0;
    for (size_t i = 0; i < n; ++i) {
      float v = ((float)s_utt[got + i] - mean) / 32768.0f;
      acc += v * v;
    }
    float rms = sqrtf((float)(acc / n));
    if (rms > peak_rms) peak_rms = rms;
    got += n;
    int ms = (int)(n / 16);
    if (rms > 0.025f) {
      voiced += ms;
      silence_ms = 0;
    } else if (voiced > 250) {
      silence_ms += ms;
      if (silence_ms > 1100) {
        why = "silence after speech";
        break;
      }
    }
    if (got > kRate * 5 && voiced > 300) {
      why = "5s cap";
      break;
    }
  }
  audio_mic_stop();
  HH_LOG("voice", "listen done: %ums audio (%ums pre-roll), %dms voiced, peak_rms=%.4f, end=%s",
         (unsigned)(got / 16), (unsigned)(s_preroll / 16), voiced, peak_rms, why);
  s_preroll = 0;

  char text[512];
  home_state_set_va(VA_THINK);
  uint32_t t_stt = millis();
  if (voiced < 150) {
    HH_LOG("voice", "no speech detected (voiced=%dms) - skipping STT", voiced);
    home_state_set_va(VA_IDLE);
    return;
  }
  if (!openai_transcribe_pcm16(s_utt, got, kRate, text, sizeof(text))) {
    HH_LOG("voice", "STT failed after %lums", (unsigned long)(millis() - t_stt));
    speak_text(s, "Sorry, I didn't catch that. Could you say it again?");
    home_state_set_va(VA_IDLE);
    return;
  }
  HH_LOG("voice", "STT (%lums): \"%s\"", (unsigned long)(millis() - t_stt), text);
  if (transcript_unintelligible(text)) {
    speak_text(s, kSorry);
    home_state_set_va(VA_IDLE);
    return;
  }
  uint32_t t_h = millis();
  handle_utterance(s, text);
  HH_LOG("voice", "handled in %lums (heap=%u)", (unsigned long)(millis() - t_h),
         (unsigned)ESP.getFreeHeap());
}

static volatile bool s_rt_abort = false;

#ifdef HEY_HOME_REALTIME
// ---- Realtime session ------------------------------------------------------
// One WebSocket per wake: mic streams up, server VAD ends the turn, reply audio
// streams back into s_tts (linear, reset per turn) and is paced into the amp.
// A reply is requested the moment the turn is committed, but playback waits
// for the transcript: local intents (timers, volume, DND...) cancel it.

static constexpr size_t kJitter = kTtsRate / 4;  // 250 ms before the amp starts
static constexpr int32_t kAmpAhead = 3072;       // < 8x512-frame DMA ring: never blocks

// PSRAM: internal RAM is reserved for TLS (weather/news/alerts need ~40 KB).
struct RtScratch {
  char sys_prompt[1536];
  rt_event_t ev, pending_done;
  char news_prompt[2048];
  char instr[2400];
};
static RtScratch *s_rt = nullptr;

// Drain the 256 ms mic DMA during both the TLS lock wait and handshake.
// Preserve the first question even if a background fetch outlasts the buffer.
static void rt_capture_task(void *arg) {
  size_t got = s_preroll;
  while (ulTaskNotifyTake(pdTRUE, 0) == 0) {
    if (got + 512 <= kMaxUtterance)
      got += audio_mic_read(s_utt + got, 512);
    else {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      break;
    }
  }
  s_preroll = got;
  xTaskNotifyGive((TaskHandle_t)arg);
  vTaskDelete(nullptr);
}

// Mic samples queued while the speaker played (and the earcon) are our own voice.
static void mic_discard_ms(uint32_t ms) {
  int16_t junk[512];
  audio_mic_start();
  uint32_t t0 = millis();
  while (millis() - t0 < ms) audio_mic_read(junk, 512);
}

// false = could not connect; s_utt/s_preroll then hold the buffered mic audio.
static bool run_realtime_session(home_state_t *s) {
  if (!s_rt) s_rt = (RtScratch *)ps_malloc(sizeof(RtScratch));
  if (!s_rt) return false;
  char *sys_prompt = s_rt->sys_prompt;
  rt_event_t &ev = s_rt->ev, &pending_done = s_rt->pending_done;
  s_rt_abort = false;
  build_system_prompt(s, sys_prompt, sizeof(s_rt->sys_prompt));
  // No listen chime here: the mic is already capturing the question and server
  // VAD would hear the chime as speech. The panel shows LISTEN instead.
  home_state_set_va(VA_LISTEN);
  audio_mic_start();
  uint32_t t_wake = millis();
  TaskHandle_t capture;
  if (xTaskCreatePinnedToCore(rt_capture_task, "rt_mic", 4096, xTaskGetCurrentTaskHandle(),
                              2, &capture, 0) != pdPASS)
    return false;
  NetLock lock("realtime");
  bool opened = rt_open(sys_prompt);
  xTaskNotifyGive(capture);
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  size_t got = s_preroll;
  if (!opened) {
    HH_LOG("rt", "connect failed after %lums", (unsigned long)(millis() - t_wake));
    return false;
  }
  HH_LOG("rt", "ready %lums after wake, %ums of mic buffered (heap=%u maxblk=%u)",
         (unsigned long)(millis() - t_wake), (unsigned)(got / 16), (unsigned)ESP.getFreeHeap(),
         (unsigned)ESP.getMaxAllocHeap());
  rt_append_pcm16_16k(s_utt, got & ~(size_t)1);
  s_preroll = 0;

  enum { P_LISTEN, P_THINK, P_FOLLOWUP } phase = P_LISTEN;
  bool mic_on = true, speech = false;
  int gate = 0;  // 0 = waiting for transcript, 1 = reply may play
  int sent_n = 0, created_n = 0, drop_upto = 0;
  char accept_id[48] = "";
  bool resp_done = false, mcp_wait = false, mcp_ready = false, have_pending = false;
  bool playing = false, first_delta = false;
  // The mic stays open until the reply plays: a pause mid-question commits a
  // turn, and more speech before playback means the question isn't over yet.
  bool rearm = false;
  int commits = 0, heard = 0;
  size_t fed = 0;
  uint32_t t_session = millis(), t_phase = t_session, t_speech = 0, t_commit = 0, t_play0 = 0;
  uint32_t t_transcript = 0, t_delta = 0;
  const char *why = "?";
  s_tts_n = 0;

  auto create = [&](const char *instr) {
    rt_response_create(instr);
    sent_n++;
    resp_done = mcp_wait = mcp_ready = false;
  };
  // Throw away every reply requested so far (speculative one included).
  auto drop_all = [&]() {
    rt_response_cancel();
    drop_upto = sent_n;
    accept_id[0] = 0;
    s_tts_n = fed = 0;
    resp_done = mcp_wait = mcp_ready = have_pending = false;
  };
  auto say = [&](const char *text) {
    snprintf(s_rt->instr, sizeof(s_rt->instr), "Say exactly this and nothing else: %s", text);
    create(s_rt->instr);
  };
  auto handle_done = [&](const rt_event_t &d) {
    if (d.n_calls) {
      for (int i = 0; i < d.n_calls; ++i) {
        char out[384];
        openai_device_tool_exec(d.calls[i].name, d.calls[i].args, out, sizeof(out));
        HH_LOG("rt", "tool %s(%s) -> %s", d.calls[i].name, d.calls[i].args, out);
        rt_tool_output(d.calls[i].call_id, out);
      }
      create(nullptr);
    } else if (d.has_mcp) {
      mcp_wait = true;
      if (mcp_ready) create(nullptr);
    } else {
      resp_done = true;
    }
  };
  auto go_remote = [&]() {
    gate = 1;
    if (have_pending) {
      have_pending = false;
      handle_done(pending_done);
    } else if (mcp_wait && mcp_ready) {
      create(nullptr);
    }
  };
  auto start_followup = [&]() {
    if (playing) audio_play_stream_end();
    playing = false;
    rt_input_clear();
    mic_discard_ms(250);  // amp DMA tail
    if (!s->dnd) audio_earcon_listen();
    mic_discard_ms(150);
    phase = P_FOLLOWUP;
    mic_on = true;
    speech = false;
    gate = 0;
    s_tts_n = fed = 0;
    first_delta = false;
    t_phase = millis();
    home_state_set_va(VA_LISTEN);
  };

  bool end = false;
  while (!end) {
    uint32_t now = millis();
    bool idle = true;
    if (s_rt_abort) {
      why = "cancelled";
      break;
    }
    if (now - t_session > HEY_HOME_RT_SESSION_MAX_MS) {
      why = "session cap";
      break;
    }

    if (mic_on) {
      int16_t buf[512];
      size_t n = audio_mic_read(buf, 512);
      if (n) {
        idle = false;
        if (!rt_append_pcm16_16k(buf, n & ~(size_t)1)) {
          why = "send failed";
          break;
        }
      }
      if (!speech && phase != P_THINK && now - t_phase > HEY_HOME_FOLLOWUP_MS) {
        why = phase == P_FOLLOWUP ? "follow-up window closed" : "no speech";
        break;
      }
      if (speech && now - t_speech > HEY_HOME_RT_MAX_UTTER_MS) {
        HH_LOG("rt", "utterance cap: forcing commit");
        rt_input_commit();
        t_speech = now;
      }
    }
    if (phase == P_THINK && !playing && now - t_commit > 30000) {
      why = "reply timeout";
      break;
    }

    if (gate == 1 && s_tts_n > fed) {
      if (!playing && (s_tts_n - fed >= kJitter || resp_done)) {
        playing = true;
        if (mic_on) {
          mic_on = false;
          audio_mic_stop();
        }
        t_play0 = millis();
        home_state_set_va(VA_SPEAK);
        HH_LOG("rt", "turn: commit -> amp %lums (transcript +%lu, first delta +%lu)",
               (unsigned long)(t_play0 - t_commit), (unsigned long)(t_transcript - t_commit),
               (unsigned long)(t_delta - t_commit));
      }
      if (playing) {
        int32_t ahead = (int32_t)fed - (int32_t)((millis() - t_play0) * (kTtsRate / 1000));
        if (ahead < 0) {  // underrun: re-anchor the clock instead of bursting
          t_play0 = millis() - (uint32_t)(fed / (kTtsRate / 1000));
          ahead = 0;
        }
        while (ahead < kAmpAhead && fed < s_tts_n) {
          size_t n = s_tts_n - fed < 512 ? s_tts_n - fed : 512;
          audio_play_stream(s_tts + fed, n, kTtsRate);
          fed += n;
          ahead += (int32_t)n;
          idle = false;
        }
      }
    }
    if (gate == 1 && resp_done && fed == s_tts_n) {
      HH_LOG("rt", "reply played (%ums of audio)", (unsigned)(fed / (kTtsRate / 1000)));
      start_followup();
      continue;
    }

    for (int i = 0; i < 4 && !end; ++i) {
      int r = rt_poll(&ev, s_tts + s_tts_n, kTtsMaxSamples - s_tts_n);
      if (r < 0) {
        why = "socket closed";
        end = true;
        break;
      }
      if (r == 0) break;
      idle = false;
      now = millis();
      switch (ev.kind) {
        case RT_EV_READY:
          HH_LOG("rt", "session.updated");
          break;
        case RT_EV_SPEECH_STARTED:
          if (phase == P_THINK) {
            if (!rearm || playing) break;
            HH_LOG("rt", "still talking: dropping reply (+%lums)", (unsigned long)(now - t_commit));
            drop_all();
            gate = 0;
            home_state_set_va(VA_LISTEN);
          }
          speech = true;
          t_speech = now;
          if (phase == P_FOLLOWUP) HH_LOG("rt", "follow-up speech");
          phase = P_LISTEN;
          break;
        case RT_EV_SPEECH_STOPPED:
          HH_LOG("rt", "speech stopped");
          break;
        case RT_EV_COMMITTED:
          if (phase == P_THINK) break;
          speech = false;
          commits++;
          rearm = true;
          phase = P_THINK;
          t_commit = now;
          gate = 0;
          s_tts_n = fed = 0;
          home_state_set_va(VA_THINK);  // no think earcon: the mic would hear it
          create(nullptr);  // speculative; played only if the transcript isn't local
          break;
        case RT_EV_TRANSCRIPT: {
          t_transcript = now;
          HH_LOG("rt", "heard (+%lums): \"%s\"", (unsigned long)(now - t_commit), ev.text);
          if (++heard != commits || phase != P_THINK || gate) break;
          if (transcript_is_wake(ev.text)) {
            drop_all();
            phase = P_LISTEN;
            t_phase = now;
            home_state_set_va(VA_LISTEN);
            break;
          }
          if (transcript_unintelligible(ev.text)) {
            drop_all();
            say(kSorry);
            gate = 1;
            break;
          }
          intent_t intent = intent_parse(ev.text);
          if (intent.handled && (intent.kind == INTENT_LOCAL_QUERY_WEATHER ||
                                 intent.kind == INTENT_LOCAL_QUERY_INDOOR ||
                                 intent.kind == INTENT_LOCAL_QUERY_TIME))
            intent.handled = false;
          if (!intent.handled) {
            go_remote();
            break;
          }
          if (intent.kind == INTENT_NEWS_BRIEF) {
            drop_all();
            rearm = false;
            if (news_build_brief_prompt(s_rt->news_prompt, sizeof(s_rt->news_prompt))) {
              snprintf(s_rt->instr, sizeof(s_rt->instr), "%s %s", HEY_HOME_SYSTEM_PROMPT,
                       s_rt->news_prompt);
              create(s_rt->instr);
              news_mark_seen_after_brief(s);
            } else {
              say("I don't have headlines right now.");
            }
            gate = 1;
            break;
          }
          char reply[256];
          if (!intent_apply(s, &intent, reply, sizeof(reply))) {
            go_remote();
            break;
          }
          if (intent.kind == INTENT_STOP) {
            why = "stop";
            end = true;
            break;
          }
          HH_LOG("rt", "local intent %d -> \"%s\"", (int)intent.kind, reply);
          drop_all();
          rearm = false;  // already applied; don't let more speech undo the reply
          if (reply[0]) say(reply);
          else resp_done = true;
          gate = 1;
          break;
        }
        case RT_EV_RESPONSE_CREATED:
          if (created_n++ >= drop_upto) strcpy(accept_id, ev.resp_id);
          break;
        case RT_EV_AUDIO:
          if (!accept_id[0] || strcmp(ev.resp_id, accept_id) != 0) break;
          if (!first_delta) {
            first_delta = true;
            t_delta = now;
          }
          // Realtime voices peak around -14 dBFS; x4 (+12 dB) lands near full scale.
          for (size_t i = s_tts_n; i < s_tts_n + ev.audio_n; ++i) {
            int32_t v = (int32_t)s_tts[i] * 4;
            s_tts[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
          }
          s_tts_n += ev.audio_n;
          break;
        case RT_EV_RESPONSE_DONE:
          if (!accept_id[0] || strcmp(ev.resp_id, accept_id) != 0) break;
          if (strcmp(ev.status, "completed") != 0)
            HH_LOG("rt", "response %s: %s", ev.resp_id, ev.status);
          if (gate == 0 && (ev.n_calls || ev.has_mcp)) {
            pending_done = ev;  // tools wait until the transcript clears the gate
            have_pending = true;
          } else {
            handle_done(ev);
          }
          break;
        case RT_EV_MCP_DONE:
          HH_LOG("rt", "%s (+%lums)", ev.text, (unsigned long)(now - t_commit));
          mcp_ready = true;
          if (mcp_wait && gate == 1) create(nullptr);
          break;
        case RT_EV_ERROR:
          if (strcmp(ev.status, "response_cancel_not_active") != 0)
            HH_LOG("rt", "server error %s: %s", ev.status, ev.text);
          break;
        default:
          break;
      }
    }
    if (idle) delay(2);
  }

  if (playing) audio_play_stream_end();
  audio_mic_stop();
  rt_close();
  HH_LOG("rt", "session end: %s after %lums", why, (unsigned long)(millis() - t_session));
  return true;
}
#endif

static void voice_task(void *) {
  for (;;) {
    uint8_t msg = 0;
    if (xQueueReceive(s_wake_q, &msg, portMAX_DELAY) != pdTRUE) continue;
    home_state_t *s = home_state_get();
    uint32_t t0 = millis();
    // Always recover UI/amp state after a session — network/TTS failure must not
    // leave SPEAK/THINK stuck or force a reboot. (C++ exceptions are off here.)
#ifdef HEY_HOME_REALTIME
    if (!run_realtime_session(s)) {
      HH_LOG("voice", "realtime unavailable - legacy STT/chat/TTS");
      run_listen_session(s, false);
    }
#else
    run_listen_session(s, true);
#endif
    openai_cancel();
    audio_play_stop();
    wake_word_reset();
    s_ring_w = 0;  // drop stale pre-roll (poll() is idle while s_busy)
    s_busy = false;
    home_state_set_va(VA_IDLE);
    HH_LOG("voice", "session over: %lums, voice task stack free=%u bytes",
           (unsigned long)(millis() - t0), (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  }
}

bool voice_pipeline_init(void) {
  if (!s_utt) s_utt = (int16_t *)ps_malloc(kMaxUtterance * sizeof(int16_t));
  if (!s_utt) s_utt = (int16_t *)malloc(kMaxUtterance * sizeof(int16_t));
  if (!s_tts) s_tts = (int16_t *)ps_malloc(kTtsMaxSamples * sizeof(int16_t));
  if (!s_ring) s_ring = (int16_t *)ps_malloc(kRingSamples * sizeof(int16_t));
  wake_word_init();
  if (!s_tts || !s_ring) {
    HH_LOG("voice", "PSRAM alloc FAILED tts=%p ring=%p", s_tts, s_ring);
    return false;
  }
  if (!s_utt) {
    HH_LOG("voice", "utterance buffer alloc FAILED (%u bytes)", (unsigned)(kMaxUtterance * 2));
    return false;
  }
  s_wake_q = xQueueCreate(2, sizeof(uint8_t));
  if (!s_wake_q) return false;
  // TLS + JSON need a real stack; loopTask is ~8 KB and panics on STT.
  xTaskCreatePinnedToCore(voice_task, "voice", 32768, nullptr, 2, nullptr, 0);
  HH_LOG("voice", "init ok: utt buf %u bytes in %s, voice task 32KB", (unsigned)(kMaxUtterance * 2),
         esp_ptr_external_ram(s_utt) ? "PSRAM" : "heap");
  return true;
}

bool voice_pipeline_busy(void) { return s_busy; }

void voice_pipeline_cancel(home_state_t *s) {
  openai_cancel();
  s_rt_abort = true;
  audio_play_stop();
  // Only voice_task releases the mic after session cleanup.
  if (s) {
    home_state_set_va(VA_BARGE);
    home_state_set_va(VA_IDLE);
  }
}

void voice_pipeline_on_wake(home_state_t *s) {
  if (!s || s_busy || !s_wake_q) {
    HH_LOG("voice", "wake ignored (busy=%d q=%d)", (int)s_busy, s_wake_q != nullptr);
    return;
  }
  s_busy = true;  // claim before queueing so poll() can't re-trigger in the gap
  // Copy the last ~1.5 s of ring audio (oldest first) into the utterance buffer.
#if defined(HEY_HOME_MWW) && defined(HEY_HOME_REALTIME)
  // The detector fires as the phrase ends. Any of it sent to server VAD reads
  // as a complete turn ("Hey Jarvis" -> greeting), so the question starts here.
  size_t want = HEY_HOME_WAKE_PREROLL_MS * (kRate / 1000);
#elif defined(HEY_HOME_MWW)
  // The detector fires as the phrase ends: keep just its tail + whatever follows.
  size_t want = kRate * 4 / 10;
#else
  size_t want = kRate * 3 / 2;
#endif
  if (want > s_ring_w) want = s_ring_w;
  for (size_t i = 0; i < want; ++i) s_utt[i] = s_ring[(s_ring_w - want + i) % kRingSamples];
  s_preroll = want;
  uint8_t msg = 1;
  if (xQueueSend(s_wake_q, &msg, 0) != pdTRUE) {
    HH_LOG("voice", "wake queue full");
    s_preroll = 0;
    s_busy = false;
    return;
  }
  HH_LOG("voice", "WAKE -> listen session queued");
}

void voice_pipeline_poll(home_state_t *s) {
#ifndef HEY_HOME_ENERGY_WAKE
  (void)s;
  return;
#endif
  if (!s || s_busy) return;
  if (s->va != VA_IDLE && s->va != VA_SPEAK) return;

  int16_t frame[512];
  audio_mic_start();
  size_t n = audio_mic_read(frame, 512);
  if (!n) return;
  for (size_t i = 0; i < n; ++i) s_ring[(s_ring_w + i) % kRingSamples] = frame[i];
  s_ring_w += n;

  if (wake_word_process(frame, n)) {
    if (s->va == VA_SPEAK) {
      voice_pipeline_cancel(s);
      home_state_set_va(VA_BARGE);
    }
    voice_pipeline_on_wake(s);
  }
}

#else
bool voice_pipeline_init(void) { return true; }
bool voice_pipeline_busy(void) { return false; }
void voice_pipeline_on_wake(home_state_t *) {}
void voice_pipeline_cancel(home_state_t *) {}
void voice_pipeline_poll(home_state_t *) {}
#endif
