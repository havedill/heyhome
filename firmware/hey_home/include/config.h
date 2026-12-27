#pragma once

#include <stdint.h>
#include <stdbool.h>

// Non-secret defaults. Secrets: config/secrets.env → build flags / NVS.

// Home defaults come from config/secrets.env (HOME_PLACE / HOME_LAT / HOME_LON / HOME_TZ).
// Voice "set home" / "set timezone" override these and persist in NVS.
#ifndef HEY_HOME_LAT
#ifdef HOME_LAT
#define HEY_HOME_LAT HOME_LAT
#else
#define HEY_HOME_LAT 0.0f
#endif
#endif
#ifndef HEY_HOME_LON
#ifdef HOME_LON
#define HEY_HOME_LON HOME_LON
#else
#define HEY_HOME_LON 0.0f
#endif
#endif
#ifndef HEY_HOME_PLACE
#ifdef HOME_PLACE
#define HEY_HOME_PLACE HOME_PLACE
#else
#define HEY_HOME_PLACE ""
#endif
#endif
#ifndef HEY_HOME_TZ
#ifdef HOME_TZ
#define HEY_HOME_TZ HOME_TZ
#else
#define HEY_HOME_TZ "UTC0"
#endif
#endif

#ifndef HEY_HOME_QUIET_START_MIN
#define HEY_HOME_QUIET_START_MIN (22 * 60)
#endif
#ifndef HEY_HOME_QUIET_END_MIN
#define HEY_HOME_QUIET_END_MIN (7 * 60)
#endif
#ifndef HEY_HOME_NIGHT_BRIGHTNESS
#define HEY_HOME_NIGHT_BRIGHTNESS 15
#endif
#ifndef HEY_HOME_DAY_BRIGHTNESS
#define HEY_HOME_DAY_BRIGHTNESS 80
#endif

#ifndef HEY_HOME_NEWS_POLL_MIN
#define HEY_HOME_NEWS_POLL_MIN 30
#endif
#ifndef HEY_HOME_NEWS_MAX_FEEDS
#define HEY_HOME_NEWS_MAX_FEEDS 5
#endif
#ifndef HEY_HOME_NEWS_MAX_ITEMS
#define HEY_HOME_NEWS_MAX_ITEMS 5
#endif
// Headlines older than this are dropped; no fresh ones → news page skipped.
#ifndef HEY_HOME_NEWS_MAX_AGE_S
#define HEY_HOME_NEWS_MAX_AGE_S (24L * 3600L)
#endif

// Idle face carousel — one focused page at a time on 64×32
#ifndef HEY_HOME_PAGE_DWELL_MS
#define HEY_HOME_PAGE_DWELL_MS 15000
#endif
#ifndef HEY_HOME_PAGE_ANIM_MS
#define HEY_HOME_PAGE_ANIM_MS 650
#endif
// "Show me the forecast" holds the page this long
#ifndef HEY_HOME_PAGE_HOLD_MS
#define HEY_HOME_PAGE_HOLD_MS 30000
#endif

// NWS active alerts (api.weather.gov, US only)
#ifndef HEY_HOME_ALERT_POLL_MIN
#define HEY_HOME_ALERT_POLL_MIN 5
#endif

// VOO / VXUS quotes (Yahoo spark, keyless)
#ifndef HEY_HOME_STOCK_POLL_MIN
#define HEY_HOME_STOCK_POLL_MIN 5
#endif

// Single-key OpenAI Realtime voice
#ifndef HEY_HOME_OPENAI_HOST
#define HEY_HOME_OPENAI_HOST "api.openai.com"
#endif
#ifndef HEY_HOME_TTS_VOICE
#define HEY_HOME_TTS_VOICE "coral"
#endif
#ifndef HEY_HOME_REALTIME_MODEL
#define HEY_HOME_REALTIME_MODEL "gpt-realtime-mini"
#endif
#ifndef HEY_HOME_RT_TRANSCRIBE_MODEL
#define HEY_HOME_RT_TRANSCRIBE_MODEL "gpt-4o-mini-transcribe"
#endif
// Keyless hosted search MCP; OpenAI calls it server-side (no device TLS).
#ifndef HEY_HOME_SEARCH_MCP_URL
#define HEY_HOME_SEARCH_MCP_URL "https://mcp.parallel.ai/mcp"
#endif
// Server VAD: silence that ends a turn.
#ifndef HEY_HOME_RT_VAD_SILENCE_MS
#define HEY_HOME_RT_VAD_SILENCE_MS 500
#endif
// Mic audio kept from just before the wake trigger. 0 drops the wake phrase
// entirely; raise to 50-100 if the first syllable of questions gets clipped.
#ifndef HEY_HOME_WAKE_PREROLL_MS
#define HEY_HOME_WAKE_PREROLL_MS 0
#endif
// After a reply, keep listening this long without the wake word.
#ifndef HEY_HOME_FOLLOWUP_MS
#define HEY_HOME_FOLLOWUP_MS 8000
#endif
// Force a turn end if the room never goes quiet.
#ifndef HEY_HOME_RT_MAX_UTTER_MS
#define HEY_HOME_RT_MAX_UTTER_MS 8000
#endif
#ifndef HEY_HOME_RT_SESSION_MAX_MS
#define HEY_HOME_RT_SESSION_MAX_MS 60000
#endif

#define HEY_HOME_SYSTEM_PROMPT                                                     \
  "You are Hey Home, a brief voice assistant on an LED display. "                  \
  "Always reply in English, whatever language the input looks like. "              \
  "If the request is unclear or not in English, reply exactly: "                  \
  "Sorry, I didn't catch that. Could you say it again? "                          \
  "Answer in at most 2 short spoken sentences. No markdown, no lists, no URLs."

struct news_feed_t {
  const char *name;
  const char *url;
  const char *category;  // empty = keep every item
  bool enabled;
};

// RSS/Atom feeds from secrets.env: NEWS_FEED_1_URL .. NEWS_FEED_5_URL
// and optional NEWS_FEED_n_NAME / NEWS_FEED_n_CATEGORY.
// No feeds → news page stays out of rotation.
inline const news_feed_t kDefaultFeeds[] = {
#ifdef NEWS_FEED_1_URL
    {
#ifdef NEWS_FEED_1_NAME
        NEWS_FEED_1_NAME,
#else
        "News 1",
#endif
        NEWS_FEED_1_URL,
#ifdef NEWS_FEED_1_CATEGORY
        NEWS_FEED_1_CATEGORY,
#else
        "",
#endif
        true},
#endif
#ifdef NEWS_FEED_2_URL
    {
#ifdef NEWS_FEED_2_NAME
        NEWS_FEED_2_NAME,
#else
        "News 2",
#endif
        NEWS_FEED_2_URL,
#ifdef NEWS_FEED_2_CATEGORY
        NEWS_FEED_2_CATEGORY,
#else
        "",
#endif
        true},
#endif
#ifdef NEWS_FEED_3_URL
    {
#ifdef NEWS_FEED_3_NAME
        NEWS_FEED_3_NAME,
#else
        "News 3",
#endif
        NEWS_FEED_3_URL,
#ifdef NEWS_FEED_3_CATEGORY
        NEWS_FEED_3_CATEGORY,
#else
        "",
#endif
        true},
#endif
#ifdef NEWS_FEED_4_URL
    {
#ifdef NEWS_FEED_4_NAME
        NEWS_FEED_4_NAME,
#else
        "News 4",
#endif
        NEWS_FEED_4_URL,
#ifdef NEWS_FEED_4_CATEGORY
        NEWS_FEED_4_CATEGORY,
#else
        "",
#endif
        true},
#endif
#ifdef NEWS_FEED_5_URL
    {
#ifdef NEWS_FEED_5_NAME
        NEWS_FEED_5_NAME,
#else
        "News 5",
#endif
        NEWS_FEED_5_URL,
#ifdef NEWS_FEED_5_CATEGORY
        NEWS_FEED_5_CATEGORY,
#else
        "",
#endif
        true},
#endif
#if !defined(NEWS_FEED_1_URL) && !defined(NEWS_FEED_2_URL) && !defined(NEWS_FEED_3_URL) && \
    !defined(NEWS_FEED_4_URL) && !defined(NEWS_FEED_5_URL)
    {"", "", "", false},
#endif
};
inline constexpr int kDefaultFeedCount = 0
#ifdef NEWS_FEED_1_URL
    + 1
#endif
#ifdef NEWS_FEED_2_URL
    + 1
#endif
#ifdef NEWS_FEED_3_URL
    + 1
#endif
#ifdef NEWS_FEED_4_URL
    + 1
#endif
#ifdef NEWS_FEED_5_URL
    + 1
#endif
    ;
