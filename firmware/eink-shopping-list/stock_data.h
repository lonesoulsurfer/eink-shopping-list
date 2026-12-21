#pragma once
#include <Arduino.h>
#include <vector>

// Share price data for the board's stock screen, from Twelve Data
// (twelvedata.com). Needs a free API key, entered in the phone web app.
//
// Free ("Basic") plan limits: 8 calls a minute, 800 a day. Every quote or
// chart download is one call. This module caches each chart range and only
// re-downloads when the data is old (see the TTLs in stock_data.cpp), so a
// normal day uses well under 200 calls.
//
// Only ever called from loop() - the downloads are blocking HTTPS requests
// (~1-2s each) and are never made from a web server callback. Nothing here
// is shared with another task, so there are no locks.

enum StockRange {
  RANGE_1D = 0,   // last trading session, 5-minute bars
  RANGE_5D,       // last 5 sessions, 30-minute bars
  RANGE_1M,       // ~1 month, daily bars
  RANGE_MAX,      // up to 2 years, daily bars (for ANT: since the IPO)
  RANGE_COUNT
};

const char* stock_range_label(StockRange r);   // "1D", "5D", "1M", "Max"

struct StockQuote {
  bool valid = false;
  String symbol;
  String name;        // "Anthropic PBC" etc.
  String currency;    // "USD" etc. - the currency prices are quoted in
  String date;        // trading day the quote is for, "YYYY-MM-DD"
  double price = 0;   // last trade (or the close, when the market is shut)
  double change = 0;  // vs previous close
  double changePct = 0;
  double prevClose = 0;
  double open = 0, high = 0, low = 0;
  double volume = 0;
  bool marketOpen = false;
  time_t fetchedAt = 0;  // wall clock (0 if the clock isn't set yet)
};

struct StockBar {
  float close;
  char dt[20];  // "YYYY-MM-DD HH:MM:SS" or "YYYY-MM-DD", exchange time
};

struct StockSeries {
  bool valid = false;
  std::vector<StockBar> bars;  // oldest first
};

// Exchange rate from the stock's currency to HOME_CURRENCY (device_settings.h):
// 1.0 when they're the same, 0 when not known yet (not downloaded, or failed).
// e.g. 1.53 means US$1 = A$1.53.
double stock_fx_rate();

// True once an API key has been saved.
bool stock_configured();

// Does the quote, or the chart for range r, need downloading? Based on age:
// short while the market is open, long while it's shut. Also true after the
// symbol or key is changed in the web app.
bool stock_needs_refresh(StockRange r);

// Downloads whatever stock_needs_refresh() says is stale (quote, the range's
// chart, and - when a holding is set and the currencies differ - the
// exchange rate). Blocking. On failure, keeps the old data and fills err with
// a short reason fit for the screen.
bool stock_refresh(StockRange r, String& err);

const StockQuote& stock_quote();
const StockSeries& stock_series(StockRange r);
