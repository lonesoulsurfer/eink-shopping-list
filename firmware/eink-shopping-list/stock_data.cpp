#include "stock_data.h"
#include "app_config.h"
#include "device_settings.h"  // HOME_CURRENCY
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

static const char* API_HOST = "https://api.twelvedata.com";

// How old data may get before it's downloaded again. While the market is
// open prices move, so intraday charts refresh every 5 minutes. While it's
// shut (which, from Australia, is most of the day) nothing changes, so the
// board only checks occasionally - mostly to notice the market opening.
static const unsigned long MIN_MS = 60UL * 1000;
static const unsigned long TTL_OPEN_INTRADAY = 5 * MIN_MS;
static const unsigned long TTL_OPEN_DAILY = 30 * MIN_MS;
static const unsigned long TTL_CLOSED_INTRADAY = 60 * MIN_MS;
static const unsigned long TTL_CLOSED_DAILY = 180 * MIN_MS;
// Exchange rates move slowly enough for a kitchen board, and forex trades
// around the clock, so one check an hour whatever the share market is doing.
static const unsigned long TTL_FX = 60 * MIN_MS;

// Most bars kept for a chart. The panel is ~840px wide, so more than this
// would only be thinned out again when drawn.
static const size_t MAX_BARS = 520;

static StockQuote quote;
static unsigned long quoteAtMs = 0;
static StockSeries series[RANGE_COUNT];
static unsigned long seriesAtMs[RANGE_COUNT] = {0};
static double fxRate = 0;          // stock currency -> HOME_CURRENCY, 0 = unknown
static String fxPair;              // e.g. "USD/AUD" - what fxRate is for
static unsigned long fxAtMs = 0;

// What the cache was downloaded for - if the symbol or key is changed in the
// web app, everything cached is thrown away.
static String cachedSymbol;
static String cachedKey;

// Free plan: 8 calls a minute. Times of the last 8 calls; if the oldest is
// under a minute old, another call would be refused by Twelve Data anyway.
static const int RATE_CALLS = 8;
static unsigned long callTimes[RATE_CALLS] = {0};
static int callIdx = 0;
static int callsMade = 0;

const char* stock_range_label(StockRange r) {
  switch (r) {
    case RANGE_1D: return "1D";
    case RANGE_5D: return "5D";
    case RANGE_1M: return "1M";
    case RANGE_MAX: return "Max";
    default: return "?";
  }
}

bool stock_configured() {
  return config_get_stock_api_key().length() > 0;
}

const StockQuote& stock_quote() { return quote; }
const StockSeries& stock_series(StockRange r) { return series[r]; }

static void checkConfigChanged() {
  String sym = config_get_stock_symbol();
  String key = config_get_stock_api_key();
  if (sym == cachedSymbol && key == cachedKey) return;
  cachedSymbol = sym;
  cachedKey = key;
  quote = StockQuote();
  quoteAtMs = 0;
  fxRate = 0;
  fxPair = "";
  fxAtMs = 0;
  for (int i = 0; i < RANGE_COUNT; i++) {
    series[i] = StockSeries();
    seriesAtMs[i] = 0;
  }
}

static bool isIntraday(StockRange r) { return r == RANGE_1D || r == RANGE_5D; }

static bool stale(bool have, unsigned long atMs, unsigned long ttl) {
  return !have || (millis() - atMs) >= ttl;
}

static bool quoteStale() {
  // Before the first quote we don't know if the market is open - the quote
  // is downloaded first anyway, so this only matters for the chart TTLs.
  return stale(quote.valid, quoteAtMs, quote.marketOpen ? TTL_OPEN_INTRADAY : TTL_CLOSED_INTRADAY);
}

static bool seriesStale(StockRange r) {
  unsigned long ttl = quote.marketOpen
      ? (isIntraday(r) ? TTL_OPEN_INTRADAY : TTL_OPEN_DAILY)
      : (isIntraday(r) ? TTL_CLOSED_INTRADAY : TTL_CLOSED_DAILY);
  return stale(series[r].valid, seriesAtMs[r], ttl);
}

// Currency the stock is quoted in (assume USD until the first quote says).
static String stockCurrency() {
  return quote.currency.length() > 0 ? quote.currency : String("USD");
}

static bool fxNeeded() {
  return config_get_stock_shares() > 0 && stockCurrency() != HOME_CURRENCY;
}

static bool fxStale() {
  String pair = stockCurrency() + "/" + HOME_CURRENCY;
  return pair != fxPair || stale(fxRate > 0, fxAtMs, TTL_FX);
}

double stock_fx_rate() {
  if (stockCurrency() == HOME_CURRENCY) return 1.0;
  if (fxPair != stockCurrency() + "/" + HOME_CURRENCY) return 0;
  return fxRate;
}

bool stock_needs_refresh(StockRange r) {
  checkConfigChanged();
  if (!stock_configured()) return false;
  return quoteStale() || seriesStale(r) || (fxNeeded() && fxStale());
}

static bool rateLimited() {
  if (callsMade < RATE_CALLS) return false;
  return millis() - callTimes[callIdx] < 61000;  // callIdx = oldest of the last 8
}

static void noteCall() {
  callTimes[callIdx] = millis();
  callIdx = (callIdx + 1) % RATE_CALLS;
  if (callsMade < RATE_CALLS) callsMade++;
}

// Numbers arrive as strings ("148.85001"); accept real numbers too.
static double num(JsonVariantConst v) {
  if (v.is<const char*>()) return atof(v.as<const char*>());
  return v.as<double>();
}

static String urlEncode(const String& s) {
  String out;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += c;
    } else {
      char buf[4];
      snprintf(buf, sizeof(buf), "%%%02X", (unsigned char)c);
      out += buf;
    }
  }
  return out;
}

// GET https://api.twelvedata.com<path>&apikey=..., parsed straight from the
// network stream (a filter keeps only the fields we use, so even a long
// chart never needs the whole response in memory).
static bool apiGet(const String& path, JsonDocument& doc, JsonDocument* filter, String& err) {
  if (rateLimited()) {
    err = "API limit - try again in a minute";
    return false;
  }
  noteCall();

  // Certificate not checked - same trade-off as Pushover in notify.cpp. The
  // connection is still encrypted; someone able to intercept your home
  // network could read the (free-tier) API key or feed the board fake
  // prices, but there's nothing more valuable at stake here.
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.useHTTP10(true);  // no chunked encoding, so the stream parses directly
  http.setTimeout(10000);
  String url = String(API_HOST) + path + "&apikey=" + urlEncode(config_get_stock_api_key());
  if (!http.begin(client, url)) {
    err = "couldn't connect";
    return false;
  }
  int code = http.GET();
  if (code <= 0) {
    err = "no internet";
    http.end();
    return false;
  }

  DeserializationError de = filter
      ? deserializeJson(doc, http.getStream(), DeserializationOption::Filter(*filter))
      : deserializeJson(doc, http.getStream());
  http.end();

  // Twelve Data reports problems as {"status":"error","code":...,"message":...},
  // sometimes with HTTP 200 and sometimes with an error status.
  if (!de && doc["status"] == "error") {
    err = doc["message"] | "API error";
    // Its messages can be long; the screen shows what fits.
    return false;
  }
  if (code != 200) {
    err = "HTTP " + String(code);
    return false;
  }
  if (de) {
    err = String("bad data (") + de.c_str() + ")";
    return false;
  }
  return true;
}

static bool fetchQuote(String& err) {
  JsonDocument doc;
  String path = "/quote?symbol=" + urlEncode(cachedSymbol);
  if (!apiGet(path, doc, nullptr, err)) return false;

  StockQuote q;
  q.symbol = doc["symbol"] | cachedSymbol.c_str();
  q.name = doc["name"] | "";
  q.currency = doc["currency"] | "";
  q.date = doc["datetime"] | "";
  q.price = num(doc["close"]);
  q.change = num(doc["change"]);
  q.changePct = num(doc["percent_change"]);
  q.prevClose = num(doc["previous_close"]);
  q.open = num(doc["open"]);
  q.high = num(doc["high"]);
  q.low = num(doc["low"]);
  q.volume = num(doc["volume"]);
  q.marketOpen = doc["is_market_open"] | false;
  if (q.price <= 0) {
    err = "no price for " + cachedSymbol;
    return false;
  }
  time_t now = time(nullptr);
  q.fetchedAt = now > 1700000000 ? now : 0;  // 0 = clock not set yet (no NTP)
  q.valid = true;
  quote = q;
  quoteAtMs = millis();
  return true;
}

static bool fetchSeries(StockRange r, String& err) {
  // order=asc: oldest first, which is the order the chart draws in.
  String path = "/time_series?symbol=" + urlEncode(cachedSymbol) + "&order=asc";
  switch (r) {
    case RANGE_1D:  path += "&interval=5min&outputsize=90"; break;   // 78 bars = one session
    case RANGE_5D:  path += "&interval=30min&outputsize=65"; break;  // 13 bars x 5 sessions
    case RANGE_1M:  path += "&interval=1day&outputsize=22"; break;
    case RANGE_MAX: path += "&interval=1day&outputsize=520"; break;  // ~2 years
    default: return false;
  }

  JsonDocument filter;
  filter["status"] = true;
  filter["message"] = true;
  filter["values"][0]["datetime"] = true;
  filter["values"][0]["close"] = true;

  JsonDocument doc;
  if (!apiGet(path, doc, &filter, err)) return false;

  JsonArrayConst values = doc["values"].as<JsonArrayConst>();
  if (values.isNull() || values.size() == 0) {
    err = "no chart data";
    return false;
  }

  StockSeries s;
  s.bars.reserve(values.size() < MAX_BARS ? values.size() : MAX_BARS);
  for (JsonVariantConst v : values) {
    StockBar b;
    b.close = (float)num(v["close"]);
    const char* dt = v["datetime"] | "";
    strlcpy(b.dt, dt, sizeof(b.dt));
    if (b.close > 0) s.bars.push_back(b);
  }

  // 1D: 90 bars can reach back into the previous session - keep only the
  // last session's bars (same date as the newest bar).
  if (r == RANGE_1D && !s.bars.empty()) {
    String lastDate = String(s.bars.back().dt).substring(0, 10);
    size_t first = s.bars.size();
    while (first > 0 && String(s.bars[first - 1].dt).substring(0, 10) == lastDate) first--;
    s.bars.erase(s.bars.begin(), s.bars.begin() + first);
  }
  if (s.bars.size() > MAX_BARS) {
    s.bars.erase(s.bars.begin(), s.bars.end() - MAX_BARS);
  }
  if (s.bars.empty()) {
    err = "no chart data";
    return false;
  }
  s.valid = true;
  series[r] = s;
  seriesAtMs[r] = millis();
  return true;
}

static bool fetchFx(String& err) {
  String pair = stockCurrency() + "/" + HOME_CURRENCY;
  JsonDocument doc;
  if (!apiGet("/exchange_rate?symbol=" + urlEncode(pair), doc, nullptr, err)) return false;
  double rate = num(doc["rate"]);
  if (rate <= 0) {
    err = "no exchange rate for " + pair;
    return false;
  }
  fxRate = rate;
  fxPair = pair;
  fxAtMs = millis();
  return true;
}

bool stock_refresh(StockRange r, String& err) {
  checkConfigChanged();
  err = "";
  if (!stock_configured()) {
    err = "no API key";
    return false;
  }
  bool ok = true;
  // Quote first: it says whether the market is open, which sets how long
  // the chart may be cached.
  if (quoteStale()) ok = fetchQuote(err);
  if (ok && seriesStale(r)) ok = fetchSeries(r, err);
  // Last, so a failure here still leaves a fresh price and chart on screen.
  if (ok && fxNeeded() && fxStale()) ok = fetchFx(err);
  if (!ok) Serial.printf("Stock: update failed - %s\n", err.c_str());
  return ok;
}
