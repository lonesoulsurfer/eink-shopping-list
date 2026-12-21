#pragma once
#include "list_store.h"
#include "favorites.h"
#include "stock_data.h"
#include "cal_model.h"
#include <vector>

// Uses the LilyGo-EPD47 library (github.com/Xinyuan-LilyGO/LilyGo-EPD47),
// a fork of vroland/epdiy. This is a PARALLEL-bus panel, not SPI - do not
// substitute GxEPD2 here, it won't drive this display.
//
// Install via: Sketch -> Include Library -> Add .ZIP Library, using the
// zip from the LilyGo-EPD47 repo (or Library Manager search "LilyGo EPD47"
// if it's listed there by the time you build this).

enum TouchTargetType {
  TOUCH_FAVORITE,
  TOUCH_JOIN_BUTTON,
  TOUCH_CLOSE_QR,   // whole-screen target while the QR screen is up
  TOUCH_SEND_BUTTON,
  TOUCH_PICK_RECIPIENT,   // id = recipient index ("0".."2")
  TOUCH_CANCEL_PICKER,
  TOUCH_STOCK_BUTTON,   // list screen: open the stock screen
  TOUCH_LIST_BUTTON,    // stock screen: back to the list
  TOUCH_STOCK_RANGE,    // stock screen: id = StockRange ("0".."3")
  // Calendar
  TOUCH_OPEN_CALENDAR,    // list screen's Calendar button
  TOUCH_CAL_TO_LIST,      // back to the shopping list
  TOUCH_CAL_AGENDA,       // switch to the 3-day view
  TOUCH_CAL_MONTH,        // switch to the month view
  TOUCH_CAL_PREV,         // previous month
  TOUCH_CAL_NEXT,         // next month
  TOUCH_CAL_TODAY,        // month view: jump to this month
  TOUCH_CAL_DAY,          // a day in the month grid; id = days since 1970
  TOUCH_CAL_BACK,         // day view: back to its month
};

// Everything the stock screen shows. Pointers must stay valid for the call.
struct StockScreen {
  bool configured = false;            // API key saved?
  const StockQuote* quote = nullptr;
  const StockSeries* series = nullptr;  // chart for `range`
  StockRange range = RANGE_1D;
  double shares = 0;                  // 0 = no position line
  double invested = 0;                // total paid, in home currency; 0 = no P&L
  double fxRate = 0;                  // stock currency -> home; 1 = same, 0 = unknown
  bool sameCurrency = true;           // home currency == stock's currency
  const char* homeSymbol = "$";       // e.g. "A$" - position line
  const char* priceSymbol = "$";      // e.g. "US$" - price line
  double refPrice = 0;                // e.g. IPO price; 0 = no reference line
  const char* refLabel = "";
  const char* statusText = nullptr;   // "Updating...", an error, or nullptr
  bool quiet = false;                 // timed update: no full-panel flash
};

struct TouchTarget {
  String id;  // favorite id; empty/unused for the join button
  TouchTargetType type;
  int x, y, w, h;  // bounding box in panel pixel coordinates
};

void display_init();

// First-time setup (no WiFi saved yet): plain instructions for joining the
// setup hotspot from a phone. No touch targets are registered while this is
// on screen. (A board that HAS saved WiFi but can't reach it keeps showing
// the list instead, with a "No WiFi" status line - see the .ino.)
void display_render_setup_screen();

// Full redraw of the list screen: title, Send + Join buttons, everyday-items
// checkboxes, ad-hoc list. Call sparingly - see note in .cpp about
// ghosting on this panel.
//   showSendButton: only when email is configured.
//   statusText: short line next to the title ("List sent", "Send failed"),
//               or nullptr/"" for none.
//   stockButtonLabel: text of the button that opens the stock screen (the
//               ticker, e.g. "ANT"), or nullptr/"" to leave it off.
void display_render(const std::vector<FavoriteItem>& favorites,
                     const std::vector<ListItem>& items,
                     bool showSendButton,
                     const char* statusText,
                     const char* stockButtonLabel);

// Stock screen: price, day change, stats, your position, a chart of the
// chosen range, range buttons (1D / 5D / 1M / Max) and a List button.
// Registers TOUCH_LIST_BUTTON and TOUCH_STOCK_RANGE targets.
void display_render_stock(const StockScreen& s);

// Dedicated full-screen QR for joinUrl, drawn large enough to scan easily.
// Registers a single whole-screen TOUCH_CLOSE_QR target. timeoutSec is
// only used for the on-screen "closes in N seconds" text; the caller
// owns the actual timer.
void display_render_qr_screen(const String& joinUrl, int timeoutSec);

// "Send the list to:" screen - one big button per recipient name, plus
// Cancel. Registers TOUCH_PICK_RECIPIENT / TOUCH_CANCEL_PICKER targets.
// timeoutSec is only for the on-screen text; the caller owns the timer.
void display_render_send_picker(const std::vector<String>& names, int timeoutSec);

// --- Calendar screens ---------------------------------------------------
// All take events already copied out of the calendar store (calendar_query),
// sorted by start. footer: one short status line at the bottom ("Updated
// 12:40"), or nullptr. message/messageDetail: shown in place of the events
// when there's nothing to show yet (not set up, first download failed...).

// Next numDays days starting at firstDay (days since 1970). more = events
// that didn't fit the query.
void display_render_cal_agenda(const std::vector<CalItem>& items, int64_t firstDay, int numDays,
                               int64_t today, size_t more, const char* footer,
                               const char* message, const char* messageDetail);

// One month. canPrev/canNext grey out the arrows at the ends of the range.
void display_render_cal_month(int year, int month, const std::vector<CalItem>& items, int64_t today,
                              bool canPrev, bool canNext, const char* footer,
                              const char* message, const char* messageDetail);

// One day's events in full (opened by tapping a day in the month view).
void display_render_cal_day(int64_t day, const std::vector<CalItem>& items, int64_t today,
                            size_t more, const char* footer);

// The days a month grid shows: from the Monday (or Sunday, see
// device_settings.h) on or before the 1st, for `weeks` whole weeks.
void cal_month_grid_range(int year, int month, int64_t& firstDay, int& weeks);

// "9:30am" / "09:30" (see CALENDAR_24_HOUR).
void cal_format_clock(CalMin t, char* out, size_t n);

// Hit-test a raw touch point against the targets drawn by the last
// display_render() call. Returns true and fills outTarget on a hit.
bool display_hit_test(int x, int y, TouchTarget& outTarget);

void display_sleep();
