#include "calendar_sync.h"
#include "app_config.h"
#include "google_roots.h"
#include "store_lock.h"
#include "panel_lock.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>
#include <string.h>

// How often to re-download, and how quickly to retry after a failure.
static const uint32_t REFRESH_MS = 15UL * 60 * 1000;
static const uint32_t RETRY_MS[] = {60UL * 1000, 2UL * 60 * 1000, 5UL * 60 * 1000};
// Parsed events kept at most (a busy family calendar has a few hundred that
// matter; the 1,500-event stress test kept 806 in 456 KB of PSRAM).
static const size_t MAX_EVENTS = 1500;
static const size_t MAX_OCCURRENCES = 4000;   // per query, before trimming to maxItems

static SemaphoreHandle_t lock_ = nullptr;     // guards everything below
static IcalParser* current_ = nullptr;        // last good copy (null = none)
static String currentUrl_;                    // the link that copy came from
static uint32_t currentHash_ = 0;
static volatile uint32_t version_ = 0;
static CalSyncStatus status_;

static TaskHandle_t task_ = nullptr;
static int failures_ = 0;
static String appliedPosix_;                  // time zone the clock is set to
static uint32_t timeWaitSteps_ = 0;

// ---------------------------------------------------------------------------

bool calendar_time_valid() {
  return time(nullptr) > 1704067200;   // after 1 Jan 2024: NTP has run
}

// NTP may only be started once WiFi is up: on esp32 core 2.0.x, starting it
// before the network stack exists crashes ("tcpip_send_msg_wait_sem:
// Invalid mbox"). Until then only the zone rules are set.
static bool ntpStarted_ = false;

void calendar_apply_time_zone() {
  String posix = config_get_tz_posix();
  if (WiFi.status() == WL_CONNECTED) {
    configTzTime(posix.c_str(), "pool.ntp.org", "time.google.com", "time.cloudflare.com");
    ntpStarted_ = true;
  } else {
    setenv("TZ", posix.c_str(), 1);
    tzset();
  }
  Serial.printf("Calendar: time zone \"%s\"%s\n", posix.c_str(), ntpStarted_ ? "" : " (clock not set yet)");
}

uint32_t calendar_data_version() { return version_; }

void calendar_sync_status(CalSyncStatus& out) {
  StoreLock l(lock_);
  out = status_;
}

void calendar_sync_request() {
  if (task_) xTaskNotifyGive(task_);
}

static void setState(CalSyncState s, const char* err = nullptr) {
  StoreLock l(lock_);
  status_.state = s;
  if (err) strlcpy(status_.error, err, sizeof(status_.error));
  else if (s == CALSYNC_OK) status_.error[0] = 0;
}

// Drops the held copy (link removed or changed - never show the old one).
static void dropData() {
  StoreLock l(lock_);
  if (current_) {
    delete current_;
    current_ = nullptr;
    currentUrl_ = "";
    currentHash_ = 0;
    status_.hasData = false;
    status_.events = 0;
    version_++;
  }
}

// FNV-1a over what the screens show, so a re-download of an unchanged
// calendar doesn't cause a screen refresh (Google stamps every download
// with a new DTSTAMP, so hashing the raw bytes wouldn't work).
static uint32_t fnv(uint32_t h, const void* p, size_t n) {
  const uint8_t* b = (const uint8_t*)p;
  for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
  return h;
}

static uint32_t contentHash(const IcalParser& p) {
  uint32_t h = 2166136261u;
  for (const IcalEvent& e : p.events) {
    h = fnv(h, e.uid, strlen(e.uid));
    h = fnv(h, e.summary, strlen(e.summary) + 1);
    h = fnv(h, e.rrule, strlen(e.rrule) + 1);
    h = fnv(h, &e.start, sizeof(e.start));
    h = fnv(h, &e.end, sizeof(e.end));
    h = fnv(h, &e.durationMin, sizeof(e.durationMin));
    h = fnv(h, &e.recurrenceId, sizeof(e.recurrenceId));
    h = fnv(h, &e.cancelled, sizeof(e.cancelled));
    for (uint32_t k = 0; k < e.exCount; k++) h = fnv(h, &p.exdates[e.exFirst + k], sizeof(IcalTime));
  }
  return h;
}

// Feeds the download straight into the parser. HTTPClient::writeToStream()
// strips the chunked-transfer framing before calling write().
class ParserSink : public Stream {
 public:
  explicit ParserSink(IcalParser& p) : p_(p) {}
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* buf, size_t n) override {
    p_.feed((const char*)buf, n);
    return n;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
 private:
  IcalParser& p_;
};

// One download. Returns true on success (and swaps the new copy in).
static bool downloadOnce(const String& url) {
  setState(CALSYNC_DOWNLOADING);
  CalMin now = cal_now_local();
  {
    StoreLock l(lock_);
    status_.lastTryLocal = now;
  }

  // Keep last month (for the month view) to 13 months ahead (◀ ▶ reach 12).
  int y, m, d;
  cal_civil_from_days(cal_day_of(now), y, m, d);
  CalMin keepFrom = cal_days_from_civil(m == 1 ? y - 1 : y, m == 1 ? 12 : m - 1, 1) * MIN_PER_DAY;
  int ty = y + 1, tm = m + 1;
  if (tm > 12) { tm = 1; ty++; }
  CalMin keepTo = cal_days_from_civil(ty, tm, 1) * MIN_PER_DAY;

  IcalParser* fresh = new IcalParser();
  String names = config_get_tz_names();
  fresh->begin(keepFrom, keepTo, names.c_str(), MAX_EVENTS);

  WiFiClientSecure client;
  client.setCACert(GOOGLE_ROOT_CAS);   // only ever send the link to the real Google
  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(20000);
  http.setConnectTimeout(15000);
  char err[96] = "";
  unsigned long t0 = millis();
  bool ok = false;

  // No screen refresh while the radio is busy (see panel_lock.h). Waits
  // for a refresh in progress to finish first.
  bool panelLocked = panel_lock_take(UINT32_MAX);
  if (!http.begin(client, url)) {
    snprintf(err, sizeof err, "The calendar link isn't a valid address");
  } else {
    int code = http.GET();
    if (code == HTTP_CODE_OK) {
      ParserSink sink(*fresh);
      int written = http.writeToStream(&sink);
      fresh->finish();
      if (written < 0) {
        snprintf(err, sizeof err, "Download cut off (%s)", http.errorToString(written).c_str());
      } else if (!fresh->stats.sawCalendar) {
        snprintf(err, sizeof err, "That link didn't return a calendar");
      } else {
        ok = true;
      }
    } else if (code == 404) {
      snprintf(err, sizeof err, "Google says the link doesn't exist (404) - use the SECRET address");
    } else if (code == 401 || code == 403) {
      snprintf(err, sizeof err, "Google refused the link (%d) - use the SECRET address", code);
    } else if (code < 0) {
      snprintf(err, sizeof err, "Couldn't reach Google (%s)", http.errorToString(code).c_str());
    } else {
      snprintf(err, sizeof err, "Google replied with error %d", code);
    }
    http.end();
  }
  client.stop();
  if (panelLocked) panel_lock_give();

  if (!ok) {
    delete fresh;
    Serial.printf("Calendar: download failed - %s\n", err);
    setState(CALSYNC_FAILED, err);
    return false;
  }

  // Count rules we can't expand (shown once only) for the status line.
  uint32_t unsupported = 0;
  for (const IcalEvent& e : fresh->events) {
    if (!e.rrule[0]) continue;
    RRule r;
    if (!rrule_parse(e.rrule, r)) unsupported++;
  }
  uint32_t hash = contentHash(*fresh);
  Serial.printf("Calendar: %llu bytes in %lu ms, %u events (%u kept)%s\n",
                (unsigned long long)fresh->stats.bytes, millis() - t0,
                (unsigned)fresh->stats.eventsSeen, (unsigned)fresh->stats.eventsKept,
                fresh->stats.droppedOverCap ? " - SOME DROPPED, over the cap" : "");

  IcalParser* old = nullptr;
  {
    StoreLock l(lock_);
    bool changed = !current_ || hash != currentHash_ || url != currentUrl_;
    if (changed) {
      old = current_;
      current_ = fresh;
      currentUrl_ = url;
      currentHash_ = hash;
      version_++;
    } else {
      old = fresh;   // identical content: keep what's there, no redraw
    }
    status_.hasData = true;
    status_.lastOkLocal = cal_now_local();
    status_.events = current_->stats.eventsKept;
    status_.otherTzEvents = current_->stats.otherTzEvents;
    status_.unsupportedRules = unsupported;
    status_.state = CALSYNC_OK;
    status_.error[0] = 0;
  }
  delete old;   // outside the lock: freeing a big copy takes a moment
  return true;
}

// Returns how long to wait before the next attempt.
static uint32_t syncStep() {
  // Time zone first: the clock and every local time on screen depend on it.
  String posix = config_get_tz_posix();
  if (posix != appliedPosix_) {
    calendar_apply_time_zone();
    appliedPosix_ = posix;
    StoreLock l(lock_);
    version_++;   // same events, different local times: screens must redraw
  }

  if (!ntpStarted_ && WiFi.status() == WL_CONNECTED) calendar_apply_time_zone();

  String url = config_get_calendar_url();
  if (url.length() == 0) {
    dropData();
    setState(CALSYNC_NOT_SET_UP, "");
    failures_ = 0;
    return REFRESH_MS;   // a new link wakes the task straight away
  }
  {
    bool stale;
    {
      StoreLock l(lock_);
      stale = current_ && currentUrl_ != url;
    }
    if (stale) dropData();   // link changed: never show the old calendar
  }
  if (!config_calendar_url_looks_right(url)) {
    setState(CALSYNC_FAILED, "Use the Google Calendar secret address (calendar.google.com/.../basic.ics)");
    return REFRESH_MS;
  }
  if (WiFi.status() != WL_CONNECTED) {
    setState(CALSYNC_WAITING_WIFI, "");
    return 10000;
  }
  if (!calendar_time_valid()) {
    setState(CALSYNC_WAITING_TIME, "");
    // NTP normally answers within seconds of WiFi coming up; if it hasn't
    // after ~30 s, start it again.
    if (++timeWaitSteps_ % 10 == 0) calendar_apply_time_zone();
    return 3000;
  }
  timeWaitSteps_ = 0;
  if (downloadOnce(url)) {
    failures_ = 0;
    return REFRESH_MS;
  }
  uint32_t wait = failures_ < 3 ? RETRY_MS[failures_] : REFRESH_MS;
  failures_++;
  return wait;
}

static void syncTask(void*) {
  for (;;) {
    uint32_t waitMs = syncStep();
    // Sleeps until the wait is over, or calendar_sync_request() wakes it.
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(waitMs));
  }
}

void calendar_sync_begin() {
  if (!lock_) lock_ = xSemaphoreCreateMutex();
  if (task_) return;
  // 16 KB stack: the TLS handshake runs on this task's stack.
  xTaskCreatePinnedToCore(syncTask, "calsync", 16384, nullptr, 1, &task_, 0);
}

bool calendar_query(CalMin from, CalMin to, size_t maxItems, std::vector<CalItem>& out, size_t* more) {
  out.clear();
  if (more) *more = 0;
  StoreLock l(lock_);
  if (!current_) return false;
  std::vector<CalOccurrence> occ;
  CalBuildStats st;
  cal_build(current_->events, current_->exdates, from, to, MAX_OCCURRENCES, occ, st);
  size_t n = occ.size() < maxItems ? occ.size() : maxItems;
  out.reserve(n);
  for (size_t i = 0; i < n; i++) {
    CalItem it;
    it.start = occ[i].start;
    it.end = occ[i].end;
    it.allDay = occ[i].allDay;
    strlcpy(it.title, current_->events[occ[i].eventIdx].summary, sizeof(it.title));
    if (!it.title[0]) strlcpy(it.title, "(no title)", sizeof(it.title));
    out.push_back(it);
  }
  if (more) *more = occ.size() - n + st.droppedOverCap;
  return true;
}
