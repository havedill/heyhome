#include "openai_client.h"
#include "app_services.h"
#include "config.h"
#include "home_state.h"
#include "intents.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <ArduinoJson.h>
#include <string.h>

static String s_api_key;

bool openai_init(const char *api_key) {
  if (!api_key || !*api_key) return false;
  s_api_key = api_key;
  return true;
}

void openai_cancel(void) {}

static void add_fn_tool(JsonArray tools, const char *name, const char *desc,
                        const char *arg_name, const char *arg_type, const char *arg_desc) {
  JsonObject t = tools.add<JsonObject>();
  t["type"] = "function";
  t["name"] = name;
  t["description"] = desc;
  JsonObject params = t["parameters"].to<JsonObject>();
  params["type"] = "object";
  JsonObject props = params["properties"].to<JsonObject>();
  JsonObject arg = props[arg_name].to<JsonObject>();
  arg["type"] = arg_type;
  arg["description"] = arg_desc;
  JsonArray req = params["required"].to<JsonArray>();
  req.add(arg_name);
}

const char *openai_api_key(void) { return s_api_key.c_str(); }

void openai_add_device_tools(JsonArray tools) {
  add_fn_tool(tools, "set_volume",
              "Set speaker volume 0-100. Use for quieter/louder or an exact level.", "percent",
              "integer", "Volume 0-100");
  add_fn_tool(tools, "set_home",
              "Change the device home location used for panel weather and voice context.",
              "place", "string", "City or place name");
  add_fn_tool(tools, "set_timezone",
              "Change the device clock timezone. Prefer US names "
              "(eastern/central/mountain/pacific/arizona/alaska/hawaii/utc) or a POSIX TZ string.",
              "timezone", "string", "Timezone name or POSIX TZ");
}

void openai_device_tool_exec(const char *tname, const char *args, char *tool_out,
                             size_t out_sz) {
  tool_out[0] = 0;
  home_state_t *st = home_state_get();
  JsonDocument adoc;
  deserializeJson(adoc, args ? args : "{}");

  if (strcmp(tname, "get_weather") == 0) {
    const char *place = adoc["location"] | "";
    if (!place[0] || !weather_lookup_place(place, tool_out, out_sz)) {
      if (!tool_out[0])
        snprintf(tool_out, out_sz, "Weather lookup failed for \"%s\".", place[0] ? place : "?");
    }
  } else if (strcmp(tname, "set_volume") == 0) {
    int pct = adoc["percent"] | -1;
    if (!st || pct < 0) {
      snprintf(tool_out, out_sz, "Need percent 0-100.");
    } else {
      intent_t intent = {};
      intent.kind = INTENT_VOLUME_SET;
      intent.value = pct;
      intent.handled = true;
      if (!intent_apply(st, &intent, tool_out, out_sz))
        snprintf(tool_out, out_sz, "Volume change failed.");
    }
  } else if (strcmp(tname, "set_home") == 0) {
    const char *place = adoc["place"] | "";
    if (!st || !place[0] || !weather_set_home(st, place, tool_out, out_sz)) {
      if (!tool_out[0])
        snprintf(tool_out, out_sz, "Could not set home to \"%s\".", place[0] ? place : "?");
    }
  } else if (strcmp(tname, "set_timezone") == 0) {
    const char *tz = adoc["timezone"] | "";
    if (!st || !tz[0] || !clock_apply_timezone(st, tz, tool_out, out_sz)) {
      if (!tool_out[0])
        snprintf(tool_out, out_sz, "Could not set timezone to \"%s\".", tz[0] ? tz : "?");
    }
  } else {
    snprintf(tool_out, out_sz, "Unknown tool \"%s\".", tname);
  }
}

#else
bool openai_init(const char *) { return false; }
void openai_cancel(void) {}
#endif
