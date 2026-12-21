// House Helper - shopping list, family calendar and share price on an e-ink board.
// LILYGO T5 4.7" E-Paper, ESP32-S3 touch version ("T5-4.7-S3"). Not the
// older non-S3 T5 4.7, which needs different code.
//
// Upgrading from the shopping-list-only firmware (1.x): your list, everyday
// items, WiFi and email settings are kept - they live in flash under the
// same names. The network name changes to http://househelper.local and the
// setup hotspot to "HouseHelper-Setup"; the board's IP address doesn't.
//
// ARDUINO IDE SETUP
//   Board package: esp32 by Espressif, v2.0.5 to 2.0.15 (tested on 2.0.15).
//   Do NOT update to 3.x - the WiFi/TLS code here targets the 2.0.x API.
//
//   Tools settings (from LilyGo's own S3 guide; the starred ones matter):
//     Board: ESP32S3 Dev Module *            USB CDC On Boot: Enabled
//     Flash Size: 16MB (128Mb) *             USB Mode: CDC and JTAG *
//     Partition Scheme: 16M Flash (3MB APP/9.9MB FATFS) *
//     PSRAM: OPI PSRAM *    (without it the display can't allocate its
//                            framebuffer and the board won't draw anything)
//     Upload Mode: UART0 / Hardware CDC *    Upload Speed: 921600
//     Erase All Flash Before Sketch Upload: Disabled (Enabled wipes your
//                                           saved WiFi, list and settings)
//   After uploading, press RESET once - the S3 can stay in its bootloader.
//
// LIBRARIES
//   - LilyGo-EPD47 - the esp32s3 BRANCH, not master
//     (github.com/Xinyuan-LilyGO/LilyGo-EPD47/tree/esp32s3, Add .ZIP Library).
//     Also provides the fonts (firasans.h, roboto12.h).
//   - ESPAsyncWebServer + AsyncTCP (tested with the ESP32Async forks)
//   - ArduinoJson v7
//   - WiFiManager by tzapu (tested with 2.0.17)
//   - SensorLib (Library Manager) - GT911 touch driver. Pins for this board:
//     SDA=18, SCL=17, TOUCH_INT=47 (from LilyGo's utilities.h).
//   HTTPClient + WiFiClientSecure (built into the ESP32 core) - stock prices.
//   QR codes use qrcode_ricmoo.h/.c in this folder, not an installed library:
//   the ESP32 core has its own, different "qrcode.h" that clashes by name
//   with Richard Moore's QRCode library, so it's renamed and kept local.
//
// SETUP - no code editing needed
//   First boot opens a WiFi hotspot, "HouseHelper-Setup". Join it from a
//   phone (or scan the QR on the screen) and a setup page opens. Enter your
//   WiFi, your time zone, plus optional extras: the Google Calendar link,
//   Pushover notifications, a Gmail account for the board's Send button,
//   and a password for wireless (OTA) updates.
//   Re-run any time from the web app. See wifi_setup.h for how it behaves
//   when the router is down or replaced.
//
// SHARE PRICE SCREEN (optional)
//   In the web app's "Share price" section, paste a free Twelve Data API key
//   (twelvedata.com). A button with the ticker (ANT by default) then appears
//   on the board next to Calendar. It opens a screen with the price, the day's
//   change, your holding's value and profit/loss in your own currency
//   (HOME_CURRENCY in device_settings.h, converted at a live exchange rate)
//   and a chart. Change the chart range
//   with the 1D / 5D / 1M / Max buttons, or pinch (zoom out) and spread
//   (zoom in) two fingers on the chart. The board goes back to the list by
//   itself after STOCK_VIEW_TIMEOUT_MS. Set your time zone in the phone web app
//   (Calendar section).

// Version check: this file and device_settings.h must come from the same
// release. If you see the error below, eink-shopping-list.ino is an older copy -
// usually because the Arduino IDE had it open (and auto-saved it) while the
// new files were being copied in. Close the IDE, copy the new files again,
// then reopen.
#define INO_BUILD 210
#include "device_settings.h"
#if FIRMWARE_BUILD != INO_BUILD
#error "eink-shopping-list.ino doesn't match the other files (mixed versions). Close the Arduino IDE, copy ALL the new files in again, then reopen."
#endif

#include <WiFi.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include "device_settings.h"
#include "app_config.h"
#include "wifi_setup.h"
#include "list_store.h"
#include "favorites.h"
#include "display_render.h"
#include "web_server.h"
#include "touch_input.h"
#include "redraw_flag.h"
#include "notify_queue.h"
#include "notify.h"
#include "email_send.h"
#include "send_request.h"
#include "stock_data.h"
#include <time.h>
#include "calendar_sync.h"

ListStore store;
FavoritesStore favorites;

// Web edits wait a few seconds before redrawing (several people may be
// adding items from phones at once, and each refresh takes ~1.5s). Taps on
// the glass redraw immediately, so a tap feels as responsive as the Join
// button. Trade-off: touch isn't read during the
// ~1.5s refresh, so a second tap made mid-refresh is ignored and needs
// repeating once the screen has updated.
static const unsigned long WEB_REDRAW_DELAY_MS = 3000;
static const unsigned long TOUCH_REDRAW_DELAY_MS = 0;
static unsigned long redrawDueMs = 0;
static bool redrawPending = false;

// Dedicated QR screen: opened by Join, closed by a tap anywhere or by the
// timeout. 30s rather than 15s - getting a phone out, opening the camera
// and focusing can easily take longer than 15s, and tap-to-close means a
// long timeout costs nothing. Change here if you disagree.
static const unsigned long QR_SCREEN_TIMEOUT_MS = 30000;
static bool qrScreenActive = false;
static unsigned long qrShownAtMs = 0;

// --- "Send" button: email the list to a nominated person ---
// One recipient: Send emails straight away. Two or three: Send opens a
// "Send the list to:" screen with a button per name (closes itself after
// PICKER_TIMEOUT_MS). Recipients are set in the web app's settings.
//
// Status shown next to the title. "Sent to <name>" is only shown while the
// list still matches what was emailed - once anyone changes it, the line
// goes away, so nobody assumes an out-of-date email covered the new items.
enum SendStatus { SEND_NONE, SEND_OK, SEND_FAILED };
static SendStatus sendStatus = SEND_NONE;
static String lastSentBody;
static String lastSentTo;      // recipient email, for the cooldown
static String lastSentName;    // recipient name, for the status line
static unsigned long lastSendMs = 0;
static bool hasSent = false;
static String statusBuf;       // backing store for currentStatusText()
static String sendingToName;   // non-empty only while an email is going out
static bool emptyNotice = false;  // "Nothing to send" after Send on an empty list
// Re-sending an UNCHANGED list to the SAME person is blocked for this long
// (stops a bored kid sending 30 identical emails). A changed list, or a
// different person, can always be sent.
static const unsigned long SEND_COOLDOWN_MS = 2UL * 60 * 1000;

static const unsigned long PICKER_TIMEOUT_MS = 30000;
static bool pickerActive = false;
static unsigned long pickerShownAtMs = 0;

// --- WiFi state as the display sees it ---
// setupScreenShowing: first-time setup instructions are on the panel (no
// saved WiFi). Nothing may redraw over them until setup completes.
// noWifiShown: the "No WiFi" status is on the panel. Shown only after WiFi
// has been down for NO_WIFI_STATUS_DELAY_MS, so a normal boot (connects in
// a few seconds) never costs an extra refresh.
static bool setupScreenShowing = false;
static bool noWifiShown = false;
static const unsigned long NO_WIFI_STATUS_DELAY_MS = 60000;

// --- Share price screen ---
// A second view alongside the list. While it's showing, web edits to the
// list don't redraw the panel (that would yank the chart away); the list is
// redrawn with every change the moment you go back to it.
enum View { VIEW_LIST, VIEW_STOCK };
static View currentView = VIEW_LIST;
static StockRange stockRange = RANGE_1D;
static unsigned long stockViewSinceMs = 0;  // opened / last touched
static String stockError;                   // last update failure, "" if none
static String stockFootBuf;                 // backing store for stockFooter()
static unsigned long stockRetryAtMs = 0;    // no automatic retry before this
// Back to the list after this long untouched - it's the kitchen board's main
// job. 0 = stay on the stock screen until List is tapped. Doesn't apply while
// the market is open (and the last update worked): then the screen stays up
// and keeps refreshing every 5 minutes until List is tapped or the market
// shuts.
static const unsigned long STOCK_VIEW_TIMEOUT_MS = 5UL * 60 * 1000;
// After a failed update, wait this long before trying again on our own
// (a tap on a range button still retries straight away).
static const unsigned long STOCK_RETRY_MS = 2UL * 60 * 1000;

// --- Calendar screens ---
// Opened from the list's Calendar button. Read-only. Whatever screen is left
// up stays up (CALENDAR_RETURN_TO_LIST_MINUTES = 0), so the 3-day view can
// sit on the wall and be read in passing; it redraws at midnight to roll
// the days forward, and when the calendar changes.
enum CalScreen { CAL_NONE, CAL_AGENDA, CAL_MONTH, CAL_DAY };
static CalScreen calScreen = CAL_NONE;
static int calYear = 2026, calMonth = 1;   // month view's month
static int64_t calDay = 0;                 // day view's day (days since 1970)
static unsigned long calLastTouchMs = 0;
static const unsigned long CAL_IDLE_MS = CALENDAR_RETURN_TO_LIST_MINUTES * 60UL * 1000;   // 0 = never
static const int AGENDA_DAYS = 3;   // today + the next 2 days
static const int CAL_MONTHS_BACK = 1, CAL_MONTHS_AHEAD = 12;
// What the calendar screen last showed, to know when it needs redrawing.
static uint32_t calShownSig = 0;
static int64_t calShownToday = 0;
static bool calRedrawPending = false;
static unsigned long calRedrawDueMs = 0;
static const unsigned long CAL_REDRAW_DELAY_MS = 2000;

static volatile bool otaInProgress = false;
static bool otaEnabled = false;

static void scheduleRedraw(unsigned long delayMs) {
  redrawDueMs = millis() + delayMs;
  redrawPending = true;
}

void setupOTA() {
  // Off unless a password was set in the setup portal - a published build
  // must never accept firmware under a shared default password.
  if (!config_ota_enabled()) {
    Serial.println("OTA disabled - set a wireless update password (8+ chars) in the");
    Serial.println("setup portal to enable it (web app: Re-run setup).");
    return;
  }
  otaEnabled = true;
  ArduinoOTA.setHostname(MDNS_HOSTNAME);
  ArduinoOTA.setPassword(config_get_ota_password().c_str());

  ArduinoOTA.onStart([]() {
    otaInProgress = true;
    Serial.println("OTA update starting...");
    // Put the panel to sleep for the duration - a firmware upload can
    // take 10-30s over WiFi and we don't want a mid-transfer redraw or
    // touch event interrupting it (or fighting it for CPU/timing).
    display_sleep();
  });
  ArduinoOTA.onEnd([]() {
    Serial.println("OTA update done, rebooting...");
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("OTA error [%u]\n", error);
    otaInProgress = false;
  });

  ArduinoOTA.begin();
  Serial.println("OTA ready - in Arduino IDE, Tools > Port should now also");
  Serial.printf("show a network port for \"%s\" once your computer is on\n", MDNS_HOSTNAME);
  Serial.println("the same WiFi. Select it instead of the USB port to flash wirelessly.");
}

// Everything that needs the network, started once, the first time WiFi
// connects after boot - which may be seconds after power-up, or much later
// if the router was down. Until then the board runs fully offline: list,
// touch and flash storage all work.
void startNetworkServices() {
  if (MDNS.begin(MDNS_HOSTNAME)) {
    Serial.printf("mDNS up: http://%s.local\n", MDNS_HOSTNAME);
  }
  web_server_begin(&store, &favorites);
  setupOTA();
  // Clock: calendar_sync sets the time zone (from the web app) and starts
  // NTP - for the calendar and the stock screen's "Updated 6:12pm" line.
  calendar_sync_request();   // first calendar download (sets the clock first)
}

// Plain-text list for the email. Built from locked copies of both stores.
String buildListText(const std::vector<FavoriteItem>& favs,
                     const std::vector<ListItem>& items, int& countOut) {
  String body;
  countOut = 0;
  for (const auto& f : favs) {
    if (!f.needed) continue;
    body += "- " + f.text + "\n";
    countOut++;
  }
  for (const auto& i : items) {
    if (i.done) continue;
    body += "- " + i.text;
    if (i.addedBy.length() > 0) body += "  (" + i.addedBy + ")";
    body += "\n";
    countOut++;
  }
  return body;
}

const char* currentStatusText(const String& currentBody) {
  if (sendingToName.length() > 0) {
    statusBuf = "Sending to " + sendingToName + "...";
    return statusBuf.c_str();
  }
  if (noWifiShown) return "No WiFi";
  if (emptyNotice && currentBody.length() == 0) return "Nothing to send";
  if (sendStatus == SEND_FAILED) return "Send failed";
  if (sendStatus == SEND_OK && currentBody == lastSentBody) {
    statusBuf = "Sent to " + lastSentName;  // display fits it to the space
    return statusBuf.c_str();
  }
  return nullptr;
}

// --- Share price screen ---------------------------------------------------

void redrawNow();  // below; closeStockView() needs it

static const char* stockFooter() {
  if (stockError.length() == 0) return nullptr;
  stockFootBuf = "Couldn't update: " + stockError;
  return stockFootBuf.c_str();
}

static void drawStock(const char* footer, bool quiet) {
  StockScreen s;
  s.configured = stock_configured();
  s.quote = &stock_quote();
  s.series = &stock_series(stockRange);
  s.range = stockRange;
  s.shares = config_get_stock_shares();
  s.invested = config_get_stock_invested();
  s.fxRate = stock_fx_rate();
  // Same currency (e.g. a US board showing a US share): plain "$" everywhere.
  // Different: "US$" on the price, "A$" on your holding, so they can't be mixed up.
  const StockQuote& sq = stock_quote();
  String cur = sq.currency.length() > 0 ? sq.currency : String("USD");
  s.sameCurrency = (cur == HOME_CURRENCY);
  static String priceSym;  // must outlive the draw call
  priceSym = s.sameCurrency ? String("$") : (cur == "USD" ? String("US$") : cur + " ");
  s.priceSymbol = priceSym.c_str();
  s.homeSymbol = s.sameCurrency ? "$" : HOME_CURRENCY_SYMBOL;
  // The reference line (IPO price) only means something for that one ticker.
  if (STOCK_REF_PRICE > 0 && config_get_stock_symbol() == STOCK_DEFAULT_SYMBOL) {
    s.refPrice = STOCK_REF_PRICE;
    s.refLabel = STOCK_REF_LABEL;
  }
  s.statusText = footer;
  s.quiet = quiet;
  display_render_stock(s);
}

// Downloads whatever is out of date for the current range, then redraws.
// With showProgress, the screen first shows "Updating..." (over the old
// chart, if there is one) so a tap gets an instant response - the same
// feedback-first approach as Send. That costs one extra refresh, so the
// timed background updates skip it.
static void updateStock(bool showProgress) {
  if (!wifi_setup_connected()) {
    stockError = "no WiFi";
    drawStock(stockFooter(), false);
    return;
  }
  if (showProgress) drawStock("Updating...", false);
  String err;
  if (stock_refresh(stockRange, err)) {
    stockError = "";
  } else {
    stockError = err;
    stockRetryAtMs = millis() + STOCK_RETRY_MS;
  }
  // Timed updates (no "Updating..." step) change only the pixels that
  // differ - no full-panel flash. A tap always gets a clean full refresh.
  drawStock(stockFooter(), !showProgress);
}

// Shows the stock screen for the current range: straight away if the data
// is fresh, otherwise via a download.
static void showStock() {
  stockViewSinceMs = millis();
  if (stock_configured() && stock_needs_refresh(stockRange)) {
    updateStock(true);
  } else {
    drawStock(stockFooter(), false);
  }
}

static void openStockView() {
  currentView = VIEW_STOCK;
  stockError = "";
  showStock();
}

static void setStockRange(StockRange r) {
  stockRange = r;
  stockError = "";
  showStock();
}

static void closeStockView() {
  currentView = VIEW_LIST;
  redrawPending = false;  // the redraw below includes any changes made meanwhile
  redrawNow();
}

void redrawNow() {
  if (currentView == VIEW_STOCK) {
    drawStock(stockFooter(), false);
    return;
  }
  auto favs = favorites.getItems();
  auto items = store.getItems();
  int count;
  String body = buildListText(favs, items, count);
  // The stock button only appears once an API key has been saved, so boards
  // that don't use it look exactly as before.
  String stockLabel = stock_configured() ? config_get_stock_symbol() : String("");
  display_render(favs, items, config_email_enabled(), currentStatusText(body),
                 stockLabel.c_str());
}

// Emails the list to recipient `index`. Blocking (~2-5s of SMTP, then one
// ~1.5s refresh); taps during it are lost, which is fine - the screen is
// about to change anyway. Used by the board's Send button, the picker and
// the phone web app. With mustRedraw (an overlay like the picker or Join
// QR was on screen), it ALWAYS redraws the list at the end, even if nothing
// was sent, so the overlay never stays up. Returns what happened, for the
// phone app's status message.
SendState sendListByEmail(size_t index, bool mustRedraw) {
  const bool fromPicker = mustRedraw;
  auto favs = favorites.getItems();
  auto items = store.getItems();
  int count;
  String body = buildListText(favs, items, count);
  std::vector<Recipient> rcpts = config_get_email_recipients();

  if (index >= rcpts.size()) {  // settings changed under us
    if (fromPicker) redrawNow();
    return SEND_STATE_FAILED;
  }
  const Recipient& to = rcpts[index];

  if (count == 0) {
    // Say so on screen - otherwise the tap looks like it did nothing.
    Serial.println("Send: list is empty, nothing to send.");
    if (!emptyNotice || fromPicker) {
      emptyNotice = true;
      redrawPending = false;
      redrawNow();
    }
    return SEND_STATE_EMPTY;
  }
  emptyNotice = false;
  if (!wifi_setup_connected()) {
    Serial.println("Send: no WiFi.");
    // Show "No WiFi" now rather than waiting for the usual delay. Skip the
    // refresh only if it's already on screen AND the picker isn't up.
    if (!noWifiShown || fromPicker) {
      noWifiShown = true;
      redrawPending = false;
      redrawNow();
    }
    return SEND_STATE_NO_WIFI;
  }
  if (hasSent && body == lastSentBody && to.email == lastSentTo &&
      millis() - lastSendMs < SEND_COOLDOWN_MS) {
    Serial.println("Send: identical list sent to them under 2 min ago - ignored.");
    if (fromPicker) redrawNow();
    return SEND_STATE_COOLDOWN;
  }

  // Feedback FIRST, like Join: the screen changes the moment Send is tapped.
  // Without this, the 2-5s Gmail conversation happened before any visible
  // change, so the button felt like it needed holding down.
  sendingToName = to.name;
  redrawPending = false;
  redrawNow();

  String subject = "Shopping list (" + String(count) + (count == 1 ? " item)" : " items)");
  String fullBody = "From the kitchen board:\n\n" + body;
  String err;
  SendState result;
  Serial.printf("Send: emailing list to %s...\n", to.name.c_str());
  if (email_send(to.email, subject, fullBody, err)) {
    result = SEND_STATE_SENT;
    Serial.println("Send: OK");
    sendStatus = SEND_OK;
    lastSentBody = body;
    lastSentTo = to.email;
    lastSentName = to.name;
    lastSendMs = millis();
    hasSent = true;
  } else {
    Serial.printf("Send: FAILED - %s\n", err.c_str());
    sendStatus = SEND_FAILED;
    result = SEND_STATE_FAILED;
  }
  sendingToName = "";
  redrawPending = false;  // this redraw includes any pending changes
  redrawNow();
  return result;
}

// Send button: straight to the only recipient, or the picker for several.
void onSendButton() {
  std::vector<Recipient> rcpts = config_get_email_recipients();
  if (rcpts.empty()) return;  // button shouldn't be showing
  if (rcpts.size() == 1) {
    sendListByEmail(0, false);
    return;
  }
  std::vector<String> names;
  for (const auto& r : rcpts) names.push_back(r.name);
  pickerActive = true;
  pickerShownAtMs = millis();
  display_render_send_picker(names, PICKER_TIMEOUT_MS / 1000);
}

void closePicker() {
  pickerActive = false;
  redrawPending = false;  // the redraw below includes any pending changes
  redrawNow();
}

// The Join QR uses the board's IP address rather than househelper.local:
// many phones (a lot of Android ones in particular) can't look up .local
// names, so the page just stays blank. The IP is read fresh each time, so
// the code stays right even if the router hands out a new address.
// Falls back to the .local name if WiFi isn't connected yet.
static String joinUrl() {
  if (wifi_setup_connected()) {
    return "http://" + WiFi.localIP().toString() + "/";
  }
  return String("http://") + MDNS_HOSTNAME + ".local/";
}

static void openQrScreen() {
  qrScreenActive = true;
  qrShownAtMs = millis();
  display_render_qr_screen(joinUrl(), QR_SCREEN_TIMEOUT_MS / 1000);
}

static void closeQrScreen() {
  qrScreenActive = false;
  redrawPending = false;  // the redraw below picks up any changes made
                          // from phones while the QR was showing
  redrawNow();
}

// ---------------------------------------------------------------------------
// Calendar

static int64_t calToday() {
  return calendar_time_valid() ? cal_day_of(cal_now_local()) : 0;
}

// Changes when what the calendar screen shows would change (new content,
// first data, failure/recovery, set up/removed) - but not on every
// re-download of an unchanged calendar.
static uint32_t calSignature() {
  CalSyncStatus st;
  calendar_sync_status(st);
  uint32_t sig = calendar_data_version() * 16u;
  sig += st.hasData ? 1 : 0;
  sig += st.state == CALSYNC_FAILED ? 2 : 0;
  sig += st.state == CALSYNC_NOT_SET_UP ? 4 : 0;
  sig += calendar_time_valid() ? 8 : 0;
  return sig;
}

static int monthIndex(int y, int m) { return y * 12 + (m - 1); }

static void calClamp() {
  int64_t today = calToday();
  if (today == 0) return;
  int ty, tm, td;
  cal_civil_from_days(today, ty, tm, td);
  int now = monthIndex(ty, tm);
  int idx = monthIndex(calYear, calMonth);
  if (idx < now - CAL_MONTHS_BACK) idx = now - CAL_MONTHS_BACK;
  if (idx > now + CAL_MONTHS_AHEAD) idx = now + CAL_MONTHS_AHEAD;
  calYear = idx / 12;
  calMonth = idx % 12 + 1;
}

static void calGoToThisMonth() {
  int64_t today = calToday();
  if (today == 0) return;
  int d;
  cal_civil_from_days(today, calYear, calMonth, d);
}

void renderCalendar() {
  CalSyncStatus st;
  calendar_sync_status(st);
  int64_t today = calToday();
  calShownSig = calSignature();
  calShownToday = today;
  calRedrawPending = false;

  // Footer: when the copy on screen is from, plus anything worth knowing.
  char footer[200] = "";
  char okAt[24] = "", tryAt[16] = "";
  if (st.hasData) cal_format_clock(st.lastOkLocal, okAt, sizeof okAt);
  cal_format_clock(st.lastTryLocal, tryAt, sizeof tryAt);
  if (st.hasData) {
    if (cal_day_of(st.lastOkLocal) != today) {
      int y, m, d;
      cal_civil_from_days(cal_day_of(st.lastOkLocal), y, m, d);
      char tmp[40];
      snprintf(tmp, sizeof tmp, "%d/%d %s", d, m, okAt);
      strlcpy(okAt, tmp, sizeof okAt);
    }
    if (st.state == CALSYNC_FAILED)
      snprintf(footer, sizeof footer, "Couldn't update at %s (%s) - showing the %s copy", tryAt, st.error, okAt);
    else
      snprintf(footer, sizeof footer, "Updated %s", okAt);
    size_t n = strlen(footer);
    if (st.unsupportedRules)
      n += snprintf(footer + n, sizeof footer - n, " - %u repeating event(s) shown once only",
                    (unsigned)st.unsupportedRules);
    if (st.otherTzEvents && n < sizeof footer)
      snprintf(footer + n, sizeof footer - n, " - %u event(s) from another time zone",
               (unsigned)st.otherTzEvents);
  }

  // Nothing to show yet: a message instead of the events.
  const char* msg = nullptr;
  const char* detail = nullptr;
  if (st.state == CALSYNC_NOT_SET_UP) {
    msg = "No calendar yet";
    detail = "On a phone, open the House Helper page (tap Join on the list screen) "
             "and paste your Google Calendar's secret address under Calendar.";
  } else if (!st.hasData) {
    if (st.state == CALSYNC_FAILED) {
      msg = "Couldn't load the calendar";
      detail = st.error;
    } else if (st.state == CALSYNC_WAITING_WIFI || !wifi_setup_connected()) {
      msg = "Waiting for WiFi...";
    } else {
      msg = "Loading the calendar...";
      detail = "This takes a few seconds.";
    }
  }

  std::vector<CalItem> items;
  size_t more = 0;
  if (calScreen == CAL_AGENDA) {
    if (!msg) calendar_query(today * MIN_PER_DAY, (today + AGENDA_DAYS) * MIN_PER_DAY, 300, items, &more);
    display_render_cal_agenda(items, today, AGENDA_DAYS, today, more, footer, msg, detail);
  } else if (calScreen == CAL_MONTH) {
    calClamp();
    int64_t first;
    int weeks;
    cal_month_grid_range(calYear, calMonth, first, weeks);
    if (!msg) calendar_query(first * MIN_PER_DAY, (first + weeks * 7) * MIN_PER_DAY, 2000, items, &more);
    int ty, tm, td;
    cal_civil_from_days(today, ty, tm, td);
    int now = monthIndex(ty, tm), idx = monthIndex(calYear, calMonth);
    display_render_cal_month(calYear, calMonth, items, today,
                             idx > now - CAL_MONTHS_BACK, idx < now + CAL_MONTHS_AHEAD,
                             footer, msg, detail);
  } else if (calScreen == CAL_DAY) {
    if (msg) {   // data vanished (link removed) while looking at a day
      calScreen = CAL_AGENDA;
      display_render_cal_agenda(items, today, AGENDA_DAYS, today, 0, footer, msg, detail);
      return;
    }
    calendar_query(calDay * MIN_PER_DAY, (calDay + 1) * MIN_PER_DAY, 100, items, &more);
    display_render_cal_day(calDay, items, today, more, footer);
  }
}

static void openCalendar() {
  calScreen = CAL_AGENDA;
  calGoToThisMonth();
  calLastTouchMs = millis();
  // No download request here: the calendar refreshes every 15 minutes on
  // its own, and a download started here would run alongside the refresh
  // below (that overlap is what froze 2.0.0 - see panel_lock.h).
  renderCalendar();
}

static void closeCalendar() {
  calScreen = CAL_NONE;
  calRedrawPending = false;
  redrawPending = false;   // the redraw below includes any pending list changes
  redrawNow();
}

static void calendarTap(const TouchTarget& t) {
  calLastTouchMs = millis();
  switch (t.type) {
    case TOUCH_CAL_TO_LIST:
      closeCalendar();
      return;
    case TOUCH_CAL_AGENDA:
      calScreen = CAL_AGENDA;
      break;
    case TOUCH_CAL_MONTH:
      calScreen = CAL_MONTH;
      calGoToThisMonth();
      break;
    case TOUCH_CAL_PREV:
    case TOUCH_CAL_NEXT: {
      int idx = monthIndex(calYear, calMonth) + (t.type == TOUCH_CAL_NEXT ? 1 : -1);
      calYear = idx / 12;
      calMonth = idx % 12 + 1;
      break;   // renderCalendar() clamps to the allowed range
    }
    case TOUCH_CAL_TODAY:
      calGoToThisMonth();
      break;
    case TOUCH_CAL_DAY:
      calDay = t.id.toInt();
      calScreen = CAL_DAY;
      break;
    case TOUCH_CAL_BACK:
      calScreen = CAL_MONTH;   // back to the month that was showing
      break;
    default:
      return;
  }
  renderCalendar();
}

void setup() {
  Serial.begin(115200);
  delay(200);

  // Order matters: the stores' mutexes and the notify queue must exist
  // before touch handling or the web server can reach them from another
  // task. Both of those start further down.
  notify_queue_init();
  send_request_init();
  store.begin();
  favorites.begin();
  display_init();
  touch_init();
  config_load();
  calendar_sync_begin();   // background task; waits for WiFi and the clock

  // Saved WiFi: show the list straight away - it's fully usable offline, and
  // WiFi connects in the background from loop(). No saved WiFi: show the
  // setup instructions until someone completes setup.
  if (wifi_setup_has_saved_credentials()) {
    redrawNow();
  } else {
    display_render_setup_screen();
    setupScreenShowing = true;
  }
  wifi_setup_start();  // returns immediately

  Serial.printf("House Helper, firmware %s\n", FIRMWARE_VERSION);
  Serial.println("Ready (WiFi connecting in the background).");
}

void loop() {
  // --- WiFi: connect / setup hotspot, never blocking ---
  if (wifi_setup_poll()) {
    startNetworkServices();  // first connection since boot
    if (setupScreenShowing) {
      setupScreenShowing = false;
      scheduleRedraw(0);  // replace the setup instructions with the list
    }
  }

  // "No WiFi" status line: shown after a sustained outage, cleared on
  // reconnect. Never drawn over the setup instructions.
  static unsigned long wifiDownSinceMs = 0;
  if (wifi_setup_connected()) {
    wifiDownSinceMs = 0;
    if (noWifiShown) {
      noWifiShown = false;
      scheduleRedraw(0);
    }
  } else {
    if (wifiDownSinceMs == 0) wifiDownSinceMs = millis() | 1;
    if (!noWifiShown && !setupScreenShowing &&
        millis() - wifiDownSinceMs > NO_WIFI_STATUS_DELAY_MS) {
      noWifiShown = true;
      scheduleRedraw(0);
    }
  }

  if (otaEnabled) ArduinoOTA.handle();

  // --- "Re-run setup" requested from the web app. Done here, not in
  // the web handler, and only after a 1s grace period so the "ok" response
  // reaches the phone before the board drops off the network. ---
  static unsigned long resetSeenAtMs = 0;
  if (web_server_reset_requested()) {
    if (resetSeenAtMs == 0) {
      resetSeenAtMs = millis() | 1;  // |1 so a millis() of 0 can't read as "unset"
      Serial.println("Reset requested from web app - restarting into setup in 1s.");
    } else if (millis() - resetSeenAtMs > 1000) {
      wifi_setup_reset_and_restart();  // does not return
    }
  }

  if (otaInProgress) {
    // Don't touch the display or handle taps mid-flash - just let the
    // OTA transfer finish (or fail) undisturbed.
    return;
  }

  // --- Physical touch on the e-ink glass ---
  TapPoint tap;
  TouchEvent ev = touch_poll(tap);

  // Pinch / spread on the stock screen: one step out / in through the ranges
  // (1D <-> 5D <-> 1M <-> Max), redrawn once the fingers lift. E-ink can't
  // animate a live zoom, so it jumps a step per gesture.
  if (ev == TOUCH_EVENT_PINCH_IN || ev == TOUCH_EVENT_PINCH_OUT) {
    Serial.println(ev == TOUCH_EVENT_PINCH_OUT ? "Gesture: spread (zoom in)"
                                               : "Gesture: pinch (zoom out)");
    if (currentView == VIEW_STOCK) {
      int r = (int)stockRange + (ev == TOUCH_EVENT_PINCH_OUT ? -1 : 1);
      if (r >= 0 && r < RANGE_COUNT) setStockRange((StockRange)r);
      else stockViewSinceMs = millis();  // already at the end - just keep it open
    }
  }

  if (ev == TOUCH_EVENT_TAP) {
    TouchTarget target;
    bool hit = display_hit_test(tap.x, tap.y, target);
    if (currentView == VIEW_STOCK) stockViewSinceMs = millis();  // still being looked at
    // Handy when checking touch on a new board: if taps log "miss" with
    // coordinates offset from where you pressed, the touch swap/mirror
    // calibration in touch_input.cpp is off, not the hit targets.
    Serial.printf("Tap (%d,%d) -> %s\n", tap.x, tap.y,
                  !hit ? "miss"
                  : target.type == TOUCH_FAVORITE ? target.id.c_str()
                  : target.type == TOUCH_JOIN_BUTTON ? "join"
                  : target.type == TOUCH_SEND_BUTTON ? "send"
                  : target.type == TOUCH_PICK_RECIPIENT ? "pick-recipient"
                  : target.type == TOUCH_CANCEL_PICKER ? "cancel-picker"
                  : target.type == TOUCH_STOCK_BUTTON ? "stock"
                  : target.type == TOUCH_LIST_BUTTON ? "list"
                  : target.type == TOUCH_STOCK_RANGE ? "range"
                  : target.type == TOUCH_CLOSE_QR ? "close-qr"
                  : target.type == TOUCH_OPEN_CALENDAR ? "calendar"
                  : "calendar-nav");
    if (hit && calScreen != CAL_NONE) {
      calendarTap(target);
    } else if (hit) {
      switch (target.type) {
        case TOUCH_FAVORITE: {
          bool nowNeeded = false;
          String text;
          if (favorites.toggleNeeded(target.id, nowNeeded, text) && nowNeeded) {
            queue_notification(text);
          }
          scheduleRedraw(TOUCH_REDRAW_DELAY_MS);
          break;
        }
        case TOUCH_JOIN_BUTTON:
          openQrScreen();  // immediate - one deliberate tap
          break;
        case TOUCH_CLOSE_QR:
          closeQrScreen();
          break;
        case TOUCH_SEND_BUTTON:
          onSendButton();
          break;
        case TOUCH_PICK_RECIPIENT:
          pickerActive = false;
          sendListByEmail((size_t)target.id.toInt(), true);
          break;
        case TOUCH_CANCEL_PICKER:
          closePicker();
          break;
        case TOUCH_STOCK_BUTTON:
          openStockView();
          break;
        case TOUCH_LIST_BUTTON:
          closeStockView();
          break;
        case TOUCH_STOCK_RANGE: {
          int r = target.id.toInt();
          if (r < 0 || r >= RANGE_COUNT) break;
          // Tapping the range already shown retries a failed update, but
          // skips a pointless refresh if everything on screen is current.
          if (r == (int)stockRange && stockError.length() == 0 &&
              !stock_needs_refresh(stockRange)) break;
          setStockRange((StockRange)r);
          break;
        }
        case TOUCH_OPEN_CALENDAR:
          openCalendar();
          break;
        default:
          break;
      }
    }
  }

  // --- Stock screen: back to the list when left alone, and keep the price
  // current while it's up (only downloads when the data is old - see the
  // TTLs in stock_data.cpp). ---
  if (currentView == VIEW_STOCK) {
    // Live market + working updates = stay up. A failed update (no WiFi, API
    // limit) or the market shutting lets the timeout apply again - measured
    // from the last touch, so after the close it goes back to the list on
    // the next pass.
    const StockQuote& sq = stock_quote();
    bool liveMarket = sq.valid && sq.marketOpen && stockError.length() == 0;
    if (!liveMarket && STOCK_VIEW_TIMEOUT_MS > 0 &&
        millis() - stockViewSinceMs > STOCK_VIEW_TIMEOUT_MS) {
      closeStockView();
    } else if (wifi_setup_connected() && (long)(millis() - stockRetryAtMs) >= 0 &&
               stock_configured() && stock_needs_refresh(stockRange)) {
      updateStock(false);
    }
  }

  if (qrScreenActive && (millis() - qrShownAtMs > QR_SCREEN_TIMEOUT_MS)) {
    closeQrScreen();
  }
  if (pickerActive && (millis() - pickerShownAtMs > PICKER_TIMEOUT_MS)) {
    closePicker();
  }

  // --- Calendar screen housekeeping: back to the list when left alone,
  // redraw when the calendar changes or the date rolls over. ---
  if (calScreen != CAL_NONE) {
    if (CAL_IDLE_MS > 0 && millis() - calLastTouchMs > CAL_IDLE_MS) {
      closeCalendar();
    } else {
      if (!calRedrawPending && (calSignature() != calShownSig || calToday() != calShownToday)) {
        calRedrawPending = true;
        calRedrawDueMs = millis() + CAL_REDRAW_DELAY_MS;
      }
      if (calRedrawPending && (long)(millis() - calRedrawDueMs) >= 0) renderCalendar();
    }
  }

  // --- Send requested from the phone web app. Same send as the board's
  // button; if the Join QR or the picker is up, it's closed first so the
  // board shows the list with "Sending to ..." like a normal send. ---
  size_t phoneSendIndex;
  if (send_request_take(phoneSendIndex)) {
    bool overlayUp = qrScreenActive || pickerActive || currentView == VIEW_STOCK ||
                     calScreen != CAL_NONE;
    qrScreenActive = false;
    pickerActive = false;
    currentView = VIEW_LIST;  // show the list with "Sending to ..." on it
    calScreen = CAL_NONE;
    Serial.println("Send: requested from the web app.");
    send_request_set_state(sendListByEmail(phoneSendIndex, overlayUp));
  }

  // --- Send any queued Pushover notifications (never from inside an
  // AsyncWebServer callback - see notify_queue.h for why). While WiFi is
  // down they stay queued (up to 8) and go out once it's back. ---
  String pendingNotify;
  if (wifi_setup_connected() && consume_pending_notification(pendingNotify)) {
    notify_needed(pendingNotify);
  }

  // --- Debounced redraw. Web edits arrive via request_redraw(); touch
  // edits call scheduleRedraw() directly above. Held off entirely while
  // the QR screen is up so a phone edit doesn't yank it away mid-scan;
  // closeQrScreen() redraws with the latest state instead. ---
  if (consume_redraw_request()) {
    scheduleRedraw(WEB_REDRAW_DELAY_MS);
  }
  if (redrawPending && !qrScreenActive && !pickerActive && !setupScreenShowing &&
      currentView == VIEW_LIST &&
      calScreen == CAL_NONE &&   // closing either screen redraws with the latest list
      (long)(millis() - redrawDueMs) >= 0) {  // rollover-safe
    redrawPending = false;
    redrawNow();
  }

  delay(50);
}
