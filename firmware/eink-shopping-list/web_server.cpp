#include "web_server.h"
#include "webpage.h"
#include "redraw_flag.h"
#include "notify_queue.h"
#include "wifi_setup.h"
#include "app_config.h"
#include "send_request.h"
#include "device_settings.h"
#include "calendar_sync.h"
#include "tz_list.h"
#include "display_render.h"   // cal_format_clock
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>

static AsyncWebServer server(80);
static ListStore* g_store = nullptr;
static FavoritesStore* g_favorites = nullptr;
static volatile bool g_resetRequested = false;  // single byte: atomic on ESP32

bool web_server_reset_requested() { return g_resetRequested; }

static bool parseBody(AsyncWebServerRequest* req, uint8_t* data, size_t len, JsonDocument& doc) {
  DeserializationError err = deserializeJson(doc, data, len);
  if (err) {
    req->send(400, "application/json", "{\"error\":\"bad json\"}");
    return false;
  }
  return true;
}

void web_server_begin(ListStore* store, FavoritesStore* favorites) {
  g_store = store;
  g_favorites = favorites;

  // no-cache: phones (iPhone home-screen web apps especially) otherwise keep
  // showing an old copy of the page after a firmware update.
  server.on("/", HTTP_GET, [](AsyncWebServerRequest* req) {
    AsyncWebServerResponse* res = req->beginResponse_P(200, "text/html", PAGE_HTML);
    res->addHeader("Cache-Control", "no-cache");
    req->send(res);
  });

  server.on("/manifest.json", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send_P(200, "application/json", MANIFEST_JSON);
  });

  // --- Ad-hoc list ---

  server.on("/api/list", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", g_store->toJson());
  });

  server.on("/api/add", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;
      String text = doc["text"] | "";
      String who = doc["addedBy"] | "";
      text.trim();
      if (text.length() == 0) {
        req->send(400, "application/json", "{\"error\":\"empty text\"}");
        return;
      }
      String id = g_store->addItem(text, who);
      if (id.length() == 0) {  // MAX_ITEMS reached - see store_limits.h
        req->send(409, "application/json", "{\"error\":\"list full\"}");
        return;
      }
      request_redraw();
      req->send(200, "application/json", "{\"id\":\"" + id + "\"}");
    });

  server.on("/api/toggle", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;
      String id = doc["id"] | "";
      bool ok = g_store->toggleDone(id);
      if (ok) request_redraw();
      req->send(ok ? 200 : 404, "application/json", ok ? "{\"ok\":true}" : "{\"error\":\"not found\"}");
    });

  server.on("/api/remove", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;
      String id = doc["id"] | "";
      bool ok = g_store->removeItem(id);
      if (ok) request_redraw();
      req->send(ok ? 200 : 404, "application/json", ok ? "{\"ok\":true}" : "{\"error\":\"not found\"}");
    });

  server.on("/api/clear-all", HTTP_POST, [](AsyncWebServerRequest* req) {
    g_store->clearAll();
    request_redraw();
    req->send(200, "application/json", "{\"ok\":true}");
  });

  // --- Everyday items (favorites) ---

  server.on("/api/favorites", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", g_favorites->toJson());
  });

  server.on("/api/favorites/toggle", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;
      String id = doc["id"] | "";
      bool nowNeeded = false;
      String text;
      bool ok = g_favorites->toggleNeeded(id, nowNeeded, text);
      if (ok) {
        if (nowNeeded) {
          // Just turned ON, not off - worth notifying about.
          queue_notification(text);
        }
        request_redraw();
      }
      req->send(ok ? 200 : 404, "application/json", ok ? "{\"ok\":true}" : "{\"error\":\"not found\"}");
    });

  server.on("/api/favorites/add", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;
      String text = doc["text"] | "";
      text.trim();
      if (text.length() == 0) {
        req->send(400, "application/json", "{\"error\":\"empty text\"}");
        return;
      }
      String id = g_favorites->addFavorite(text);
      if (id.length() == 0) {  // MAX_FAVORITES reached - see store_limits.h
        req->send(409, "application/json", "{\"error\":\"list full\"}");
        return;
      }
      request_redraw();
      req->send(200, "application/json", "{\"id\":\"" + id + "\"}");
    });

  server.on("/api/favorites/remove", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;
      String id = doc["id"] | "";
      bool ok = g_favorites->removeFavorite(id);
      if (ok) request_redraw();
      req->send(ok ? 200 : 404, "application/json", ok ? "{\"ok\":true}" : "{\"error\":\"not found\"}");
    });

  // --- Shopping trip export: clears ad-hoc list AND resets favorite flags ---

  server.on("/api/export-complete", HTTP_POST, [](AsyncWebServerRequest* req) {
    g_store->clearAll();
    g_favorites->resetAllNeeded();
    request_redraw();
    req->send(200, "application/json", "{\"ok\":true}");
  });

  // --- Sending settings: sender Gmail + up to 3 named recipients, each with
  // an email address, a mobile number for texts, or both ---
  // The app password is write-only: GET only says whether one is saved, it
  // never sends it back to the phone. Anyone on the home WiFi can change
  // these (the web app has no login) - acceptable for a household board.

  server.on("/api/settings/email", HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    doc["from"] = config_get_email_from();
    doc["passwordSet"] = config_get_email_app_password().length() > 0;
    doc["maxRecipients"] = (int)MAX_RECIPIENTS;
    JsonArray arr = doc["recipients"].to<JsonArray>();
    for (const auto& r : config_get_recipients()) {
      JsonObject o = arr.add<JsonObject>();
      o["name"] = r.name;
      o["email"] = r.email;
      o["phone"] = r.phone;
    }
    String out;
    serializeJson(doc, out);
    req->send(200, "application/json", out);
  });

  server.on("/api/settings/email", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;

      String from = config_compact(doc["from"] | "");
      if (from.length() > 0 && from.indexOf('@') <= 0) {
        req->send(400, "application/json", "{\"error\":\"The Gmail address doesn't look right.\"}");
        return;
      }
      // Blank password field = keep the saved one (the page never has it).
      String pass = doc["password"] | "";
      if (config_compact(pass).length() == 0) pass = config_get_email_app_password();

      std::vector<Recipient> list;
      for (JsonObject o : doc["recipients"].as<JsonArray>()) {
        Recipient r;
        r.name = o["name"] | "";
        r.email = config_compact(o["email"] | "");
        String phoneIn = o["phone"] | "";
        phoneIn.trim();
        if (r.email.length() == 0 && phoneIn.length() == 0) continue;  // blank row
        if (r.email.length() > 0 && r.email.indexOf('@') <= 0) {
          req->send(400, "application/json",
                    "{\"error\":\"One of the email addresses doesn't look right.\"}");
          return;
        }
        if (phoneIn.length() > 0) {
          r.phone = config_clean_phone(phoneIn);
          if (r.phone.length() == 0) {
            req->send(400, "application/json",
                      "{\"error\":\"One of the mobile numbers doesn't look right.\"}");
            return;
          }
        }
        list.push_back(r);
      }
      if (list.size() > MAX_RECIPIENTS) {
        req->send(400, "application/json", "{\"error\":\"Up to 3 recipients.\"}");
        return;
      }

      config_set_email_sender(from, pass);
      config_set_recipients(list);
      config_save();
      request_redraw();  // the Send button may appear or disappear
      req->send(200, "application/json", "{\"ok\":true}");
    });

  // --- Share price screen settings: Twelve Data API key (write-only, like
  // the Gmail app password), ticker, and an optional holding. ---

  server.on("/api/settings/stock", HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    doc["keySet"] = config_get_stock_api_key().length() > 0;
    doc["symbol"] = config_get_stock_symbol();
    doc["shares"] = config_get_stock_shares();
    doc["invested"] = config_get_stock_invested();
    doc["homeCurrency"] = HOME_CURRENCY;
    String out;
    serializeJson(doc, out);
    req->send(200, "application/json", out);
  });

  // --- Calendar settings: the Google Calendar link and the time zone ---
  // Like the Gmail app password, the link is write-only: anyone with it can
  // read the calendar, so GET only says whether one is saved.

  server.on("/api/settings/calendar", HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    doc["linkSet"] = config_calendar_configured();
    doc["tzIndex"] = config_get_tz_index();
    doc["tzCustom"] = config_get_tz_custom();
    JsonArray zones = doc["zones"].to<JsonArray>();
    for (int i = 0; i < TIME_ZONE_COUNT; i++) zones.add(TIME_ZONES[i].label);

    CalSyncStatus st;
    calendar_sync_status(st);
    static const char* const STATES[] = {"notset", "nowifi", "notime", "downloading", "ok", "failed"};
    doc["state"] = STATES[st.state];
    doc["hasData"] = st.hasData;
    char t[16] = "";
    if (st.hasData) cal_format_clock(st.lastOkLocal, t, sizeof t);
    doc["updated"] = t;
    doc["error"] = st.error;
    doc["events"] = st.events;
    String out;
    serializeJson(doc, out);
    req->send(200, "application/json", out);
  });

  server.on("/api/settings/stock", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;
      // Blank key field = keep the saved one (the page never has it).
      String key = config_compact(doc["key"] | "");
      if (key.length() == 0) key = config_get_stock_api_key();
      String symbol = doc["symbol"] | "";
      double shares = doc["shares"] | 0.0;
      double invested = doc["invested"] | 0.0;
      if (shares < 0 || invested < 0) {
        req->send(400, "application/json", "{\"error\":\"Shares and amount invested can't be negative.\"}");
        return;
      }
      config_set_stock(key, symbol, shares, invested);
      config_save();
      request_redraw();  // the list screen's stock button may appear
      req->send(200, "application/json", "{\"ok\":true}");
    });

  server.on("/api/settings/calendar", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
      // A long link plus JSON can arrive in more than one piece; this
      // handler only deals with a body that came in one go (it always does
      // at this size, but don't silently mis-parse if it ever doesn't).
      if (index != 0 || len != total) {
        req->send(413, "application/json", "{\"error\":\"Too long.\"}");
        return;
      }
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;

      bool remove = doc["removeLink"] | false;
      String link = doc["link"] | "";
      String compact = config_compact(link);
      if (compact.startsWith("webcal://")) compact = "https://" + compact.substring(9);
      if (!remove && compact.length() > 0) {
        if (compact.length() > MAX_CALENDAR_URL_BYTES) {
          req->send(400, "application/json", "{\"error\":\"That link is too long.\"}");
          return;
        }
        if (!config_calendar_url_looks_right(compact)) {
          req->send(400, "application/json",
                    "{\"error\":\"That doesn't look like a Google Calendar secret address. It should "
                    "start with https://calendar.google.com/calendar/ical/ and end with .ics\"}");
          return;
        }
      }
      int tz = doc["tzIndex"] | config_get_tz_index();
      String custom = doc["tzCustom"] | "";
      custom.trim();
      if (tz == TIME_ZONE_CUSTOM && (custom.length() == 0 || custom.length() > MAX_TZ_POSIX_BYTES)) {
        req->send(400, "application/json", "{\"error\":\"Type the time zone rule for 'Other'.\"}");
        return;
      }
      if (tz != TIME_ZONE_CUSTOM && (tz < 0 || tz >= TIME_ZONE_COUNT)) {
        req->send(400, "application/json", "{\"error\":\"Unknown time zone.\"}");
        return;
      }

      if (remove) config_set_calendar_url("");
      else if (compact.length() > 0) config_set_calendar_url(compact);   // blank = keep
      config_set_tz(tz, custom);
      config_save();
      calendar_sync_request();   // download / re-apply the time zone now
      req->send(200, "application/json", "{\"ok\":true}");
    });

  server.on("/api/calendar/refresh", HTTP_POST, [](AsyncWebServerRequest* req) {
    calendar_sync_request();
    req->send(200, "application/json", "{\"ok\":true}");
  });

  // --- Email the list from the phone ---
  // Only files the request; loop() does the actual send (see send_request.h)
  // and the page polls /api/send-status for the result.

  server.on("/api/send", HTTP_POST, [](AsyncWebServerRequest* req) {},
    nullptr,
    [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
      JsonDocument doc;
      if (!parseBody(req, data, len, doc)) return;
      if (!config_email_enabled()) {
        req->send(400, "application/json", "{\"error\":\"Email isn't set up yet.\"}");
        return;
      }
      // Index into the people WITH an email, the same list the board's own
      // Send picker uses (text-only people can't be emailed).
      int index = doc["recipient"] | -1;
      std::vector<Recipient> rcpts = config_get_email_recipients();
      if (index < 0 || (size_t)index >= rcpts.size()) {
        req->send(400, "application/json", "{\"error\":\"Unknown recipient.\"}");
        return;
      }
      uint32_t id = send_request_submit((size_t)index, rcpts[index].name);
      if (id == 0) {
        req->send(409, "application/json", "{\"error\":\"Already sending - try again in a moment.\"}");
        return;
      }
      req->send(200, "application/json", "{\"id\":" + String(id) + "}");
    });

  server.on("/api/version", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", "{\"version\":\"" FIRMWARE_VERSION "\"}");
  });

  server.on("/api/send-status", HTTP_GET, [](AsyncWebServerRequest* req) {
    uint32_t id;
    SendState state;
    String name;
    send_request_status(id, state, name);
    JsonDocument doc;
    doc["id"] = id;
    doc["state"] = send_state_name(state);
    doc["name"] = name;
    String out;
    serializeJson(doc, out);
    req->send(200, "application/json", out);
  });

  // --- Re-run setup (forgets WiFi only), no computer needed ---

  server.on("/api/reset-config", HTTP_POST, [](AsyncWebServerRequest* req) {
    // send() only QUEUES the response - the AsyncTCP task transmits it
    // after this handler returns. So this handler must return promptly and
    // must not restart the board or tear down WiFi itself: delaying here
    // would block the very task that sends the response, and erasing the
    // WiFi config from inside the network stack's own task is asking for
    // trouble. loop() does the reset ~1s later instead.
    req->send(200, "application/json", "{\"ok\":true}");
    g_resetRequested = true;
  });

  server.begin();
}
