#pragma once
// Turns the parsed feed into the list the screens draw from: every
// occurrence in the display window, repeating events expanded, cancelled
// dates removed, moved dates shown at their new time, all in board-local
// time and sorted.
#include "ical_parser.h"
#include "rrule.h"

struct CalOccurrence {
  CalMin start;        // board-local
  CalMin end;          // board-local, >= start (all-day: midnight after the last day)
  bool allDay;
  uint32_t eventIdx;   // into the IcalParser::events it was built from (for the title)
};

struct CalBuildStats {
  uint32_t occurrences = 0;
  uint32_t droppedOverCap = 0;
  uint32_t unsupportedRules = 0;   // shown once only; see rrule.h
  uint32_t runawayRules = 0;       // hit the expansion safety limit
};

// One line on a calendar screen: an occurrence with its title copied in, so
// the screens can draw without holding on to the parsed feed.
struct CalItem {
  CalMin start;
  CalMin end;
  bool allDay;
  char title[ICAL_SUMMARY_MAX];
};

// Builds occurrences overlapping the board-local window [winFrom, winTo).
void cal_build(const std::vector<IcalEvent>& events, const std::vector<IcalTime>& exdates,
               CalMin winFrom, CalMin winTo, size_t maxOccurrences,
               std::vector<CalOccurrence>& out, CalBuildStats& stats);
