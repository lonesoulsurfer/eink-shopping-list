#pragma once
// Repeat rules (RRULE) for the calendar: parsing and working out the actual
// dates. Deliberately a SUBSET of RFC 5545 - the parts calendar apps
// produce for normal family events:
//
//   FREQ=DAILY / WEEKLY / MONTHLY / YEARLY, INTERVAL, COUNT, UNTIL, WKST,
//   BYDAY ("MO,WE", "2TU", "-1FR"), BYMONTHDAY ("15", "-1"), BYMONTH,
//   BYSETPOS ("last weekday of the month" style rules).
//
// Anything else (BYHOUR, BYWEEKNO, BYYEARDAY, hourly rules, ...) marks the
// rule unsupported. The caller then shows only the first occurrence and
// logs it, rather than guessing and showing wrong dates.
#include "ical_parser.h"

enum RRuleFreq : uint8_t { RR_NONE, RR_DAILY, RR_WEEKLY, RR_MONTHLY, RR_YEARLY };

struct RRule {
  RRuleFreq freq = RR_NONE;
  int interval = 1;
  int count = -1;            // -1 = no COUNT
  IcalTime until;            // valid = has UNTIL
  int wkst = 1;              // week start: 0 = Sunday, 1 = Monday (RFC default)

  uint8_t byDayN = 0;
  int8_t byDayOrd[14];       // 0 = every such weekday, else 1..5 / -1..-5
  uint8_t byDayWd[14];       // 0 = Sunday ... 6 = Saturday

  uint8_t byMonthDayN = 0;
  int8_t byMonthDay[31];     // 1..31 or -1..-31

  uint16_t byMonthMask = 0;  // bit m set = month m (1..12)

  uint8_t bySetPosN = 0;
  int16_t bySetPos[8];

  bool supported = false;
  char unsupportedWhy[24] = "";
};

// Returns rule.supported.
bool rrule_parse(const char* text, RRule& out);

typedef void (*RRuleEmit)(CalMin start, void* ctx);

// Calls emit(start) for every occurrence whose time range overlaps
// [winFrom, winTo), in order.
//
// All times are in the frame of the event's DTSTART: board-local for
// TZID/floating/all-day events, UTC for 'Z' events - the caller converts the
// window in, and each occurrence back out. untilFrame is UNTIL in that same
// frame (or CALMIN_NONE). EXDATEs are NOT applied here, but excluded dates
// still count towards COUNT, as RFC 5545 requires - so the caller removes
// them afterwards. DTSTART itself is always the first occurrence.
//
// Returns false if expansion hit the safety limit on iterations (a rule
// that never produces a date, e.g. "every Feb 30th").
static const CalMin CALMIN_NONE = INT64_MAX;
bool rrule_expand(const RRule& r, CalMin dtstart, int32_t durationMin, CalMin untilFrame,
                  CalMin winFrom, CalMin winTo, RRuleEmit emit, void* ctx);

// Latest possible start of the series, for dropping finished series early
// while streaming. CALMIN_NONE if it runs forever (or we can't tell).
CalMin rrule_series_end_bound(const RRule& r, CalMin dtstart, CalMin untilFrame);
