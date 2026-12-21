#pragma once
// Streaming iCalendar (.ics) reader for the board.
//
// A Google Calendar "secret address" feed contains the WHOLE calendar,
// every event since it was created, so it can be hundreds of KB. This
// reader never holds the file: feed() takes it in whatever chunks the
// network delivers, and only events that can matter for the display
// window are kept. Everything else (descriptions, attendees, alarms, old
// one-off events) is skipped as it streams past.
//
// Plain C++, no Arduino headers - it is built and tested on a PC too.
#include "cal_time.h"
#include <stddef.h>
#include <string>
#include <vector>

// How a DTSTART/DTEND/EXDATE/... value was written in the feed.
enum IcalTimeKind : uint8_t {
  ICAL_LOCAL = 0,  // wall clock in the board's time zone (TZID=..., or floating)
  ICAL_UTC = 1,    // ends in 'Z'
  ICAL_DATE = 2,   // VALUE=DATE (all-day), t = midnight of that day
};

struct IcalTime {
  CalMin t = 0;
  uint8_t kind = ICAL_LOCAL;
  bool valid = false;
};

// Text limits. Titles longer than this are cut (the display can't show
// more than ~40 characters of one anyway).
static const size_t ICAL_UID_MAX = 96;
static const size_t ICAL_SUMMARY_MAX = 80;
static const size_t ICAL_RRULE_MAX = 200;

struct IcalEvent {
  char uid[ICAL_UID_MAX];
  char summary[ICAL_SUMMARY_MAX];
  char rrule[ICAL_RRULE_MAX];   // "" = not repeating
  IcalTime start;
  IcalTime end;                 // DTEND, if given
  int32_t durationMin;          // DURATION, if given (else -1)
  IcalTime recurrenceId;        // valid = this is a one-off change to a repeating event
  bool cancelled;               // STATUS:CANCELLED
  uint32_t exFirst, exCount;    // this event's EXDATEs in IcalParser::exdates
};

struct IcalStats {
  uint32_t eventsSeen = 0;
  uint32_t eventsKept = 0;
  uint32_t droppedOverCap = 0;   // kept events beyond maxEvents
  uint32_t otherTzEvents = 0;    // TZID different from the board's zone
  uint32_t longLines = 0;        // lines cut at the line buffer limit
  uint64_t bytes = 0;
  bool sawCalendar = false;      // a BEGIN:VCALENDAR was seen (an error page won't have one)
};

class IcalParser {
 public:
  // keepFrom/keepTo: board-local window; events entirely outside it are
  // dropped while streaming (repeating events are kept while the series
  // could still reach the window). boardTz: the IANA names that share the
  // board's rules, space-separated ("Australia/Sydney Australia/Melbourne");
  // events in any other TZID are still shown, but treated as if they were in
  // the board's zone, and counted in stats.
  void begin(CalMin keepFrom, CalMin keepTo, const char* boardTz, size_t maxEvents);
  void feed(const char* data, size_t len);
  void finish();   // call once after the last chunk

  std::vector<IcalEvent> events;
  std::vector<IcalTime> exdates;
  IcalStats stats;

 private:
  void onChar(char c);
  void onLine(const std::string& line);
  void onProperty(const std::string& name, const std::string& params, const std::string& value);
  void endEvent();
  bool keepCurrent();
  bool isBoardZone(const std::string& tzid) const;

  CalMin keepFrom_ = 0, keepTo_ = 0;
  std::string boardTz_;
  size_t maxEvents_ = 0;

  // Line assembly (RFC 5545 "folding": a line starting with a space or tab
  // continues the previous one).
  std::string line_;
  bool lineReady_ = false;   // a complete line is waiting to see if the next one continues it
  bool lastWasCR_ = false;
  bool atLineStart_ = true;
  bool truncated_ = false;

  // Component state.
  bool inEvent_ = false;
  int nestedDepth_ = 0;      // VALARM etc. inside the current VEVENT
  IcalEvent cur_;
  std::vector<IcalTime> curEx_;
  bool curOtherTz_ = false;
};

// Parses a date or date-time value ("20261025", "20261025T090000",
// "20261025T090000Z") using the VALUE/TZID parameters. Returns invalid on
// anything it doesn't understand.
IcalTime ical_parse_time(const std::string& value, bool valueIsDate);

// "P1D", "PT1H30M", "P2W" -> minutes; -1 if not understood.
int32_t ical_parse_duration(const std::string& value);

// Event end as a board-local time, from DTEND or DURATION (defaults: all-day
// lasts one day, timed events with neither have zero length).
CalMin ical_local(const IcalTime& t);
CalMin ical_event_end_local(const IcalEvent& e);

// Turns a title into something the e-ink fonts can draw: unescapes iCal
// text, maps common accented letters and typographic quotes/dashes to
// ASCII, drops emoji and anything else outside printable ASCII, and
// collapses runs of spaces. Output fits in outSize (including the NUL).
void ical_clean_text(const std::string& in, char* out, size_t outSize);
