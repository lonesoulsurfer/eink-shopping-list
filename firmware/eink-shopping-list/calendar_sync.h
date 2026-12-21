#pragma once
// Keeps a copy of the family calendar on the board.
//
// A background task downloads the Google Calendar link every 15 minutes
// (sooner after a failure, or straight away when the link or time zone
// changes) and keeps the parsed result in PSRAM. If a download fails, the
// last good copy stays on screen - a router reboot doesn't blank the
// calendar. The screens never touch the download; they ask for the events
// in a date range with calendar_query(), which copies them out under a lock.
#include <Arduino.h>
#include <vector>
#include "cal_model.h"

enum CalSyncState : uint8_t {
  CALSYNC_NOT_SET_UP,     // no calendar link saved
  CALSYNC_WAITING_WIFI,
  CALSYNC_WAITING_TIME,   // connected, but the clock hasn't been set yet
  CALSYNC_DOWNLOADING,
  CALSYNC_OK,             // last attempt worked
  CALSYNC_FAILED,         // last attempt failed (any earlier copy is still shown)
};

struct CalSyncStatus {
  CalSyncState state = CALSYNC_NOT_SET_UP;
  bool hasData = false;      // a good copy is held (may be older than the last attempt)
  CalMin lastOkLocal = 0;    // when that copy was downloaded (board-local)
  CalMin lastTryLocal = 0;
  char error[96] = "";       // short, for the screen and the phone app
  uint32_t events = 0;       // events kept from the feed
  uint32_t otherTzEvents = 0;
  uint32_t unsupportedRules = 0;
};

// Call once from setup(), after config_load(). Starts the background task;
// it does nothing until WiFi is up and the clock is set.
void calendar_sync_begin();

// Ask for a download now (link or time zone changed, "Refresh" tapped).
// Safe from any task.
void calendar_sync_request();

// Bumped whenever the calendar's CONTENT changes (not on every download -
// Google's feed changes its timestamp every time). Screens redraw when it
// moves.
uint32_t calendar_data_version();

void calendar_sync_status(CalSyncStatus& out);

// Occurrences overlapping [from, to) in board-local time, sorted, titles
// copied. Returns false if there's no data yet. At most maxItems are
// returned; *more (optional) gets how many were left out.
bool calendar_query(CalMin from, CalMin to, size_t maxItems, std::vector<CalItem>& out,
                    size_t* more = nullptr);

// Clock: true once NTP has set a plausible date.
bool calendar_time_valid();

// Applies the time zone setting to the clock and (re)starts NTP. The sync
// task calls this itself whenever the setting changes - after saving a new
// time zone, just call calendar_sync_request().
void calendar_apply_time_zone();
