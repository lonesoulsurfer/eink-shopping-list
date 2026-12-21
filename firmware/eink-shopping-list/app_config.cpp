#include "app_config.h"
#include "store_lock.h"
#include "store_limits.h"   // utf8Truncate
#include "tz_list.h"
#include <Preferences.h>
#include <ArduinoJson.h>
#include "device_settings.h"  // STOCK_DEFAULT_SYMBOL

static Preferences prefs;
static const char* NVS_NAMESPACE = "shopcfg";
static SemaphoreHandle_t cfgMutex = nullptr;

static String pushoverToken;
static String pushoverKey;
static String otaPassword;
static String emailFrom;
static String emailAppPass;
static std::vector<Recipient> recipients;
static String stockKey;
static String stockSymbol;
static double stockShares = 0;
static double stockInvested = 0;  // total, in HOME_CURRENCY

// Ticker: upper case, letters/digits/dot/dash only ("brk.b" -> "BRK.B").
static String cleanSymbol(const String& s) {
  String out;
  for (size_t i = 0; i < s.length() && out.length() < MAX_STOCK_SYMBOL_BYTES; i++) {
    char c = toupper((unsigned char)s[i]);
    if (isalnum((unsigned char)c) || c == '.' || c == '-') out += c;
  }
  return out.length() > 0 ? out : String(STOCK_DEFAULT_SYMBOL);
}

static String calendarUrl;
static int tzIndex = 0;
static String tzCustom;

String config_compact(const String& s) {
  String out;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') out += c;
  }
  return out;
}

String config_name_from_email(const String& email) {
  int at = email.indexOf('@');
  String name = at > 0 ? email.substring(0, at) : email;
  return utf8Truncate(name, MAX_RECIPIENT_NAME_BYTES);
}

String config_clean_phone(const String& s) {
  String out;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c >= '0' && c <= '9') out += c;
    else if (c == '+' && out.length() == 0) out += c;
    else if (c == ' ' || c == '-' || c == '.' || c == '(' || c == ')') continue;
    else return "";  // letters or other junk: not a phone number
  }
  size_t digits = out.length() - (out.startsWith("+") ? 1 : 0);
  if (digits < 6 || digits > 15) return "";
  return out;
}

static String recipientsToJson() {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (const auto& r : recipients) {
    JsonObject o = arr.add<JsonObject>();
    o["name"] = r.name;
    o["email"] = r.email;
    if (r.phone.length() > 0) o["phone"] = r.phone;
  }
  String out;
  serializeJson(doc, out);
  return out;
}

void config_load() {
  if (!cfgMutex) cfgMutex = xSemaphoreCreateMutex();
  StoreLock lock(cfgMutex);
  prefs.begin(NVS_NAMESPACE, true);
  pushoverToken = prefs.getString("pushover_token", "");
  pushoverKey = prefs.getString("pushover_key", "");
  otaPassword = prefs.getString("ota_pass", "");
  emailFrom = prefs.getString("mail_from", "");
  emailAppPass = prefs.getString("mail_pass", "");
  String rcptJson = prefs.getString("mail_rcpts", "");
  stockKey = prefs.getString("stk_key", "");
  stockSymbol = cleanSymbol(prefs.getString("stk_sym", STOCK_DEFAULT_SYMBOL));
  stockShares = prefs.getDouble("stk_shares", 0);
  stockInvested = prefs.getDouble("stk_inv", 0);
  calendarUrl = prefs.getString("cal_url", "");
  tzIndex = prefs.getInt("tz_idx", 0);
  tzCustom = prefs.getString("tz_custom", "");
  prefs.end();
  if (tzIndex != TIME_ZONE_CUSTOM && (tzIndex < 0 || tzIndex >= TIME_ZONE_COUNT)) tzIndex = 0;
  if (tzIndex == TIME_ZONE_CUSTOM && tzCustom.length() == 0) tzIndex = 0;

  recipients.clear();
  JsonDocument doc;
  if (rcptJson.length() > 0 && !deserializeJson(doc, rcptJson)) {
    for (JsonObject o : doc.as<JsonArray>()) {
      if (recipients.size() >= MAX_RECIPIENTS) break;
      Recipient r;
      r.name = o["name"].as<String>();
      r.email = o["email"] | "";
      r.phone = config_clean_phone(o["phone"] | "");
      if (r.email.indexOf('@') <= 0) r.email = "";
      if (r.email.length() > 0 || r.phone.length() > 0) recipients.push_back(r);
    }
  }
}

void config_save() {
  StoreLock lock(cfgMutex);
  prefs.begin(NVS_NAMESPACE, false);
  prefs.putString("pushover_token", pushoverToken);
  prefs.putString("pushover_key", pushoverKey);
  prefs.putString("ota_pass", otaPassword);
  prefs.putString("mail_from", emailFrom);
  prefs.putString("mail_pass", emailAppPass);
  prefs.putString("mail_rcpts", recipientsToJson());
  prefs.putString("stk_key", stockKey);
  prefs.putString("stk_sym", stockSymbol);
  prefs.putDouble("stk_shares", stockShares);
  prefs.putDouble("stk_inv", stockInvested);
  prefs.putString("cal_url", calendarUrl);
  prefs.putInt("tz_idx", tzIndex);
  prefs.putString("tz_custom", tzCustom);
  prefs.end();
}

String config_get_stock_api_key() { StoreLock l(cfgMutex); return stockKey; }
String config_get_stock_symbol() { StoreLock l(cfgMutex); return stockSymbol; }
double config_get_stock_shares() { StoreLock l(cfgMutex); return stockShares; }
double config_get_stock_invested() { StoreLock l(cfgMutex); return stockInvested; }

void config_set_stock(const String& apiKey, const String& symbol, double shares, double invested) {
  StoreLock l(cfgMutex);
  stockKey = utf8Truncate(config_compact(apiKey), MAX_STOCK_KEY_BYTES);
  stockSymbol = cleanSymbol(symbol);
  stockShares = (shares > 0 && shares < 1e9) ? shares : 0;
  stockInvested = (invested > 0 && invested < 1e12) ? invested : 0;
}

String config_get_pushover_token() { StoreLock l(cfgMutex); return pushoverToken; }
String config_get_pushover_key() { StoreLock l(cfgMutex); return pushoverKey; }
void config_set_pushover_token(const String& token) { StoreLock l(cfgMutex); pushoverToken = token; }
void config_set_pushover_key(const String& key) { StoreLock l(cfgMutex); pushoverKey = key; }

String config_get_ota_password() { StoreLock l(cfgMutex); return otaPassword; }
void config_set_ota_password(const String& password) { StoreLock l(cfgMutex); otaPassword = password; }
bool config_ota_enabled() { StoreLock l(cfgMutex); return otaPassword.length() >= OTA_PASSWORD_MIN_LEN; }

String config_get_email_from() { StoreLock l(cfgMutex); return emailFrom; }
String config_get_email_app_password() { StoreLock l(cfgMutex); return emailAppPass; }

void config_set_email_sender(const String& from, const String& appPassword) {
  StoreLock l(cfgMutex);
  emailFrom = utf8Truncate(config_compact(from), MAX_EMAIL_BYTES);
  emailAppPass = config_compact(appPassword);
}

std::vector<Recipient> config_get_recipients() { StoreLock l(cfgMutex); return recipients; }

std::vector<Recipient> config_get_email_recipients() {
  StoreLock l(cfgMutex);
  std::vector<Recipient> out;
  for (const auto& r : recipients)
    if (r.email.length() > 0) out.push_back(r);
  return out;
}

void config_set_recipients(const std::vector<Recipient>& list) {
  StoreLock l(cfgMutex);
  recipients.clear();
  for (const auto& in : list) {
    if (recipients.size() >= MAX_RECIPIENTS) break;
    Recipient r;
    r.email = utf8Truncate(config_compact(in.email), MAX_EMAIL_BYTES);
    if (r.email.indexOf('@') <= 0) r.email = "";
    r.phone = utf8Truncate(config_clean_phone(in.phone), MAX_PHONE_BYTES);
    if (r.email.length() == 0 && r.phone.length() == 0) continue;
    String name = in.name;
    name.trim();
    r.name = name.length() > 0 ? utf8Truncate(name, MAX_RECIPIENT_NAME_BYTES)
           : r.email.length() > 0 ? config_name_from_email(r.email)
           : r.phone;
    recipients.push_back(r);
  }
}

bool config_email_enabled() {
  StoreLock l(cfgMutex);
  if (emailFrom.indexOf('@') <= 0 || emailAppPass.length() == 0) return false;
  for (const auto& r : recipients)
    if (r.email.length() > 0) return true;
  return false;
}

// --- Calendar ---

String config_get_calendar_url() { StoreLock l(cfgMutex); return calendarUrl; }

void config_set_calendar_url(const String& url) {
  StoreLock l(cfgMutex);
  String u = config_compact(url);   // pasted links often carry spaces/newlines
  // "webcal://" is the same feed; Google itself always gives https.
  if (u.startsWith("webcal://")) u = "https://" + u.substring(9);
  calendarUrl = u.length() <= MAX_CALENDAR_URL_BYTES ? u : String("");
}

bool config_calendar_configured() { StoreLock l(cfgMutex); return calendarUrl.length() > 0; }

bool config_calendar_url_looks_right(const String& url) {
  // Google-only in this version: the board only carries Google's
  // certificates (google_roots.h), so any other host would fail anyway.
  return url.startsWith("https://calendar.google.com/calendar/ical/") && url.endsWith(".ics");
}

int config_get_tz_index() { StoreLock l(cfgMutex); return tzIndex; }
String config_get_tz_custom() { StoreLock l(cfgMutex); return tzCustom; }

void config_set_tz(int index, const String& customPosix) {
  StoreLock l(cfgMutex);
  String c = customPosix;
  c.trim();
  if (index == TIME_ZONE_CUSTOM) {
    if (c.length() == 0 || c.length() > MAX_TZ_POSIX_BYTES) return;   // keep the old setting
    tzIndex = TIME_ZONE_CUSTOM;
    tzCustom = c;
  } else if (index >= 0 && index < TIME_ZONE_COUNT) {
    tzIndex = index;
  }
}

String config_get_tz_posix() {
  StoreLock l(cfgMutex);
  return tzIndex == TIME_ZONE_CUSTOM ? tzCustom : String(TIME_ZONES[tzIndex].posix);
}

String config_get_tz_names() {
  StoreLock l(cfgMutex);
  return tzIndex == TIME_ZONE_CUSTOM ? String("") : String(TIME_ZONES[tzIndex].names);
}
