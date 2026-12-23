#include "SettingsSave.h"
#include "../Scraping/Scraping.h"
#include "../Utility/Utility.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ENGINE_IDS ENGINE_COUNT

int settings_save_handler(UrlParams *params) {
  const char *theme = "";
  const char *locale = "";
  const char *query = "";
  const char *default_engine = "all";
  int default_engine_present = 0;
  int engines_present = 0;
  int blacklist_present = 0;
  int blacklist_enabled = 0;
  char selected_ids[ENGINE_COUNT][32];
  int selected_count = 0;

  if (params) {
    for (int i = 0; i < params->count; i++) {
      if (strcmp(params->params[i].key, "theme") == 0) {
        theme = params->params[i].value;
      } else if (strcmp(params->params[i].key, "locale") == 0) {
        locale = params->params[i].value;
      } else if (strcmp(params->params[i].key, "blocked_results") == 0) {
        char *value = strdup(params->params[i].value);
        if (value) {
          char *out = value;
          for (const char *in = value; *in; in++) {
            if (*in != '\r' || in[1] != '\n')
              *out++ = *in;
          }
          *out = '\0';
          if (strlen(value) <= (MAX_VALUE_LEN - 1) / 3) {
            char *encoded = curl_easy_escape(NULL, value, 0);
            if (encoded && strlen(encoded) < MAX_VALUE_LEN) {
              set_cookie("blocked_results", encoded,
                         "Fri, 31 Dec 2038 23:59:59 GMT", "/", false, false);
            }
            curl_free(encoded);
          }
          free(value);
        }
      } else if (strcmp(params->params[i].key, "server_blacklist_present") == 0) {
        blacklist_present = 1;
      } else if (strcmp(params->params[i].key, "server_blacklist") == 0) {
        blacklist_enabled = strcmp(params->params[i].value, "1") == 0;
      } else if (strcmp(params->params[i].key, "q") == 0) {
        query = params->params[i].value;
      } else if (strcmp(params->params[i].key, "default_engine") == 0) {
        default_engine = params->params[i].value;
        default_engine_present = 1;
      } else if (strcmp(params->params[i].key, "engines_present") == 0) {
        engines_present = 1;
      } else if (strncmp(params->params[i].key, "engine_", 7) == 0 &&
                 strcmp(params->params[i].value, "1") == 0) {
        const char *engine_id = params->params[i].key + 7;
        if (engine_id[0] != '\0' && is_engine_id_enabled(engine_id) &&
            selected_count < ENGINE_COUNT) {
          strncpy(selected_ids[selected_count], engine_id,
                  sizeof(selected_ids[selected_count]) - 1);
          selected_ids[selected_count]
                      [sizeof(selected_ids[selected_count]) - 1] = '\0';
          selected_count++;
        }
      }
    }
  }

  if (blacklist_present && get_server_blacklist()) {
    set_cookie("server_blacklist", blacklist_enabled ? "1" : "0",
               "Fri, 31 Dec 2038 23:59:59 GMT", "/", false, false);
  }

  if (strlen(theme) > 0) {
    set_cookie("theme", theme, "Fri, 31 Dec 2038 23:59:59 GMT", "/", false,
               false);
  }
  if (strlen(locale) > 0) {
    set_cookie("locale", locale, "Fri, 31 Dec 2038 23:59:59 GMT", "/", false,
               false);
  }

  if (engines_present) {
    char cookie_value[512];
    cookie_value[0] = '\0';
    size_t used = 0;
    cookie_value[0] = '\0';
    for (int i = 0; i < selected_count; i++) {
      const char *id = selected_ids[i];
      size_t idlen = strlen(id);
      if (i > 0) {
        if (used + 1 < sizeof(cookie_value)) {
          cookie_value[used++] = '+';
          cookie_value[used] = '\0';
        } else {
          break;
        }
      }
      if (used + idlen < sizeof(cookie_value)) {
        memcpy(cookie_value + used, id, idlen);
        used += idlen;
        cookie_value[used] = '\0';
      } else {
        break;
      }
    }
    set_cookie("engines", cookie_value, "Fri, 31 Dec 2038 23:59:59 GMT", "/",
               false, false);
  }

  if (default_engine_present) {
    const char *validated_default = "all";

    for (int i = 0; i < ENGINE_COUNT; i++) {
      if (!ENGINE_REGISTRY[i].enabled ||
          strcmp(default_engine, ENGINE_REGISTRY[i].id) != 0)
        continue;

      int selected = !engines_present;
      for (int j = 0; j < selected_count; j++) {
        if (strcmp(selected_ids[j], ENGINE_REGISTRY[i].id) == 0) {
          selected = 1;
          break;
        }
      }

      if (selected)
        validated_default = ENGINE_REGISTRY[i].id;
      break;
    }

    set_cookie("default_engine", validated_default,
               "Fri, 31 Dec 2038 23:59:59 GMT", "/", false, false);
  }

  char redirect_url[512];
  snprintf(redirect_url, sizeof(redirect_url), "/settings?q=%s", query);
  send_redirect(redirect_url);

  return 0;
}
