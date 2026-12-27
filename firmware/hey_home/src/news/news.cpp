#include "app_services.h"
#include "net_lock.h"
#include "config.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

static char s_seen[HEY_HOME_SEEN_GUIDS][HEY_HOME_GUID_LEN];
static int s_seen_n = 0;
static char s_latest_titles[HEY_HOME_NEWS_MAX_FEEDS * HEY_HOME_NEWS_MAX_ITEMS][96];
static uint8_t s_latest_feed[HEY_HOME_NEWS_MAX_FEEDS * HEY_HOME_NEWS_MAX_ITEMS];
static int s_latest_n = 0;

static bool guid_seen(const char *g) {
  for (int i = 0; i < s_seen_n; ++i) {
    if (strncmp(s_seen[i], g, HEY_HOME_GUID_LEN) == 0) return true;
  }
  return false;
}

static void guid_remember(const char *g) {
  if (!g || !*g) return;
  if (guid_seen(g)) return;
  int idx = s_seen_n < HEY_HOME_SEEN_GUIDS ? s_seen_n++ : (s_seen_n = HEY_HOME_SEEN_GUIDS);
  if (idx >= HEY_HOME_SEEN_GUIDS) {
    // ring: drop oldest
    memmove(s_seen[0], s_seen[1], sizeof(s_seen) - HEY_HOME_GUID_LEN);
    idx = HEY_HOME_SEEN_GUIDS - 1;
  }
  strncpy(s_seen[idx], g, HEY_HOME_GUID_LEN - 1);
  s_seen[idx][HEY_HOME_GUID_LEN - 1] = 0;
}

static void scrub_headline(String &s) {
  // Drop tags, decode common entities, keep printable ASCII for the LED ticker.
  for (;;) {
    int lt = s.indexOf('<');
    if (lt < 0) break;
    int gt = s.indexOf('>', lt);
    if (gt > lt)
      s.remove(lt, gt - lt + 1);
    else {
      s.remove(lt);
      break;
    }
  }
  s.replace("&amp;", "&");
  s.replace("&lt;", "<");
  s.replace("&gt;", ">");
  s.replace("&quot;", "\"");
  s.replace("&apos;", "'");
  s.replace("&#39;", "'");
  s.replace("&#34;", "\"");
  s.replace("&nbsp;", " ");
  s.replace("&#160;", " ");
  // Numeric &#NNN; / &#xHH;
  for (;;) {
    int a = s.indexOf("&#");
    if (a < 0) break;
    int b = s.indexOf(';', a + 2);
    if (b < 0 || b - a > 8) break;
    String num = s.substring(a + 2, b);
    int code = 0;
    if (num.startsWith("x") || num.startsWith("X"))
      code = (int)strtol(num.c_str() + 1, nullptr, 16);
    else
      code = atoi(num.c_str());
    char repl[2] = {'?', 0};
    if (code >= 32 && code < 127) repl[0] = (char)code;
    else if (code == 0x2013 || code == 0x2014) repl[0] = '-';  // – —
    else if (code == 0x2018 || code == 0x2019) repl[0] = '\'';
    else if (code == 0x201C || code == 0x201D) repl[0] = '"';
    else if (code == 0x2026) {
      s = s.substring(0, a) + "..." + s.substring(b + 1);
      continue;
    }
    s = s.substring(0, a) + repl + s.substring(b + 1);
  }
  // Named leftovers → strip the &...; blob
  for (;;) {
    int a = s.indexOf('&');
    if (a < 0) break;
    int b = s.indexOf(';', a + 1);
    if (b < 0 || b - a > 12) {
      s.setCharAt(a, ' ');
      break;
    }
    s.remove(a, b - a + 1);
  }
  // Non-ASCII / control → space or drop
  for (int i = 0; i < (int)s.length();) {
    unsigned char c = (unsigned char)s[i];
    if (c < 32 || c == 127) {
      s.remove(i, 1);
      continue;
    }
    if (c >= 128) {
      // UTF-8 multi-byte: drop sequence, keep a simple dash/quote if common
      int n = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
      s.remove(i, n);
      continue;
    }
    ++i;
  }
  while (s.indexOf("  ") >= 0) s.replace("  ", " ");
  s.trim();
}

static void extract_tag(const String &xml, const char *tag, String &out) {
  String open = String("<") + tag;
  int a = xml.indexOf(open);
  if (a < 0) {
    out = "";
    return;
  }
  a = xml.indexOf('>', a);
  if (a < 0) {
    out = "";
    return;
  }
  int b = xml.indexOf(String("</") + tag + ">", a);
  if (b < 0) {
    out = "";
    return;
  }
  out = xml.substring(a + 1, b);
  out.replace("<![CDATA[", "");
  out.replace("]]>", "");
  out.trim();
  scrub_headline(out);
}

// RSS items can carry several <category> tags. Empty want keeps the item.
static bool item_has_category(const String &chunk, const char *want) {
  if (!want || !*want) return true;
  int pos = 0;
  while (true) {
    int a = chunk.indexOf("<category", pos);
    if (a < 0) return false;
    a = chunk.indexOf('>', a);
    if (a < 0) return false;
    int b = chunk.indexOf("</category>", a);
    if (b < 0) return false;
    String cat = chunk.substring(a + 1, b);
    cat.replace("<![CDATA[", "");
    cat.replace("]]>", "");
    cat.trim();
    if (cat.equalsIgnoreCase(want)) return true;
    pos = b + 11;
  }
}

static int64_t days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  int64_t era = (y >= 0 ? y : y - 399) / 400;
  int64_t yoe = y - era * 400;
  int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

// "+0500" / "-05:00" / "Z" / "GMT" / "EST"/"CDT".. → seconds east of UTC.
static long zone_offset(const char *z) {
  while (*z == ' ') ++z;
  if (*z == '+' || *z == '-') {
    int hh = 0, mm = 0;
    if (sscanf(z + 1, "%2d:%2d", &hh, &mm) < 2) sscanf(z + 1, "%2d%2d", &hh, &mm);
    long off = hh * 3600L + mm * 60L;
    return *z == '-' ? -off : off;
  }
  static const char kUs[] = "ECMP";
  const char *p = z[0] ? strchr(kUs, z[0]) : nullptr;
  if (p && (z[1] == 'S' || z[1] == 'D') && z[2] == 'T')
    return (-5L - (p - kUs) + (z[1] == 'D')) * 3600L;
  return 0;
}

// RFC 822 ("Tue, 22 Dec 2026 10:00:00 GMT") or ISO 8601 → UTC epoch; 0 if unparseable.
static time_t parse_feed_date(const String &s) {
  static const char *kMon = "JanFebMarAprMayJunJulAugSepOctNovDec";
  const char *c = s.c_str();
  int y, mo, d, h, mi, se = 0, n = 0;
  if (sscanf(c, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &se, &n) == 6) {
    c += n;
    while (*c == '.' || (*c >= '0' && *c <= '9')) ++c;
  } else {
    const char *comma = strchr(c, ',');
    if (comma) c = comma + 1;
    char mon[4] = {0};
    if (sscanf(c, "%d %3s %d %d:%d:%d%n", &d, mon, &y, &h, &mi, &se, &n) != 6) return 0;
    const char *m = strstr(kMon, mon);
    if (!m || !mon[0]) return 0;
    mo = (int)(m - kMon) / 3 + 1;
    c += n;
  }
  int64_t t = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + se;
  return (time_t)(t - zone_offset(c));
}

bool news_init(void) {
  memset(s_seen, 0, sizeof(s_seen));
  s_seen_n = 0;
  s_latest_n = 0;
  return true;
}

// Only net_task advances the sweep. A preempted feed retries at the same index.
static uint32_t s_deadline;
static bool news_yield() {
  return voice_pipeline_busy() || ota_busy() || (int32_t)(millis() - s_deadline) >= 0;
}

bool news_poll(home_state_t *s, uint32_t deadline) {
  static int next = 0;
  static bool refreshed = false;
  s_deadline = deadline;
  if (!s || news_yield()) return false;
  time_t now = time(nullptr);
  if (now < 1700000000) return false;  // SNTP not synced: can't judge freshness
  while (next < kDefaultFeedCount && next < HEY_HOME_NEWS_MAX_FEEDS) {
    int f = next;
    ++next;
    if (!kDefaultFeeds[f].enabled) continue;
    String xml;
    {
      NetLock lock("news");
      if (news_yield()) {
        --next;
        return false;
      }
      WiFiClientSecure client;
      client.setInsecure();
      client.setHandshakeTimeout(3);
      HTTPClient http;
      if (!http.begin(client, kDefaultFeeds[f].url)) continue;
      http.setConnectTimeout(2500);
      http.setTimeout(2500);
      int code = http.GET();
      if (code != 200 || !http_read_body_yielding(http, xml, 2500, 192 * 1024, news_yield)) {
        http.end();
        if (news_yield()) {
          --next;
          HH_LOG("news", "yielding %s", kDefaultFeeds[f].name);
        }
        break;
      }
      HH_LOG("news", "feed %s %u B", kDefaultFeeds[f].name, (unsigned)xml.length());
      http.end();
    }

    int pos = 0;
    int items = 0;
    int kept = 0;
    // Category filters skip most items, so keep scanning past the first few.
    while (kept < HEY_HOME_NEWS_MAX_ITEMS && items < 40) {
      int item = xml.indexOf("<item", pos);
      if (item < 0) item = xml.indexOf("<entry", pos);
      if (item < 0) break;
      int item_end = xml.indexOf("</item>", item);
      if (item_end < 0) item_end = xml.indexOf("</entry>", item);
      if (item_end < 0) break;
      String chunk = xml.substring(item, item_end);
      pos = item_end + 1;
      items++;
      if (!item_has_category(chunk, kDefaultFeeds[f].category)) continue;
      String title, guid, link;
      extract_tag(chunk, "title", title);
      // Google News titles end with " - Publisher". A blank story arrives as
      // "- Publisher" and must not reach the ticker.
      if (!title.length() || title[0] == '-') {
        title = "";
      } else {
        int dash = title.lastIndexOf(" - ");
        if (dash > 24) title = title.substring(0, dash);
      }
      extract_tag(chunk, "guid", guid);
      if (guid.isEmpty()) extract_tag(chunk, "id", guid);
      extract_tag(chunk, "link", link);
      if (guid.isEmpty()) guid = link.length() ? link : title;
      String date;
      extract_tag(chunk, "pubDate", date);
      if (date.isEmpty()) extract_tag(chunk, "published", date);
      if (date.isEmpty()) extract_tag(chunk, "updated", date);
      time_t pub = parse_feed_date(date);
      if (pub <= 0 || now - pub > HEY_HOME_NEWS_MAX_AGE_S) continue;
      if (!title.length()) continue;
      if (!refreshed) {
        s_latest_n = 0;
        s->news_unread = false;
        refreshed = true;
      }
      if (s_latest_n < (int)(sizeof(s_latest_titles) / sizeof(s_latest_titles[0]))) {
        strncpy(s_latest_titles[s_latest_n], title.c_str(), sizeof(s_latest_titles[0]) - 1);
        s_latest_feed[s_latest_n] = (uint8_t)f;
        s_latest_n++;
        kept++;
      }
      if (!guid_seen(guid.c_str())) s->news_unread = true;
      if ((items & 3) == 0) delay(1);  // scrub/indexOf on big XML is CPU-heavy
    }
    break;
  }
  if (next < kDefaultFeedCount) return false;
  if (!refreshed) {  // nothing fresh anywhere: drop yesterday's list
    s_latest_n = 0;
    s->news_unread = false;
  }
  next = 0;
  refreshed = false;
  return true;
}

bool news_build_brief_prompt(char *out, size_t out_sz) {
  if (!out || out_sz < 32) return false;
  size_t n = 0;
  // Must fit the on-device TTS PCM buffer (~30s). Longer replies get cut mid-sentence.
  n += snprintf(out + n, out_sz - n,
                "Spoken news brief of these headlines: at most 3 short sentences "
                "(~20 seconds). No URLs, no lists:\n");
  // One headline from each feed, up to two stories.
  bool used[HEY_HOME_NEWS_MAX_FEEDS] = {};
  int picked = 0;
  for (int i = 0; i < s_latest_n && picked < 2 && n + 8 < out_sz; ++i) {
    int f = s_latest_feed[i];
    if (f < 0 || f >= HEY_HOME_NEWS_MAX_FEEDS || used[f]) continue;
    used[f] = true;
    picked++;
    n += snprintf(out + n, out_sz - n, "- %s\n", s_latest_titles[i]);
  }
  return picked > 0;
}

void news_mark_seen_after_brief(home_state_t *s) {
  // Mark all current titles as seen via hash-as-guid
  for (int i = 0; i < s_latest_n; ++i) {
    guid_remember(s_latest_titles[i]);
  }
  if (s) s->news_unread = false;
}

int news_latest_count(void) { return s_latest_n; }

const char *news_latest_title(int i) {
  if (i < 0 || i >= s_latest_n) return nullptr;
  return s_latest_titles[i];
}

#else
bool news_init(void) { return true; }
bool news_poll(home_state_t *, uint32_t) { return true; }
bool news_build_brief_prompt(char *, size_t) { return false; }
void news_mark_seen_after_brief(home_state_t *) {}
int news_latest_count(void) { return 0; }
const char *news_latest_title(int) { return nullptr; }
#endif
