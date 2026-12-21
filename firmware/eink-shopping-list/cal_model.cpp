#include "cal_model.h"
#include <string.h>
#include <algorithm>

namespace {

struct BuildCtx {
  const IcalEvent* ev;
  uint32_t idx;
  const std::vector<IcalEvent>* events;
  const std::vector<IcalTime>* exdates;
  const std::vector<uint32_t>* overrides;   // indices of RECURRENCE-ID events
  bool utcFrame;
  int32_t frameDur;
  std::vector<CalOccurrence>* out;
  size_t maxOcc;
  CalBuildStats* stats;
};

// Same instant? Compared in board-local minutes; an all-day value (or an
// all-day event) matches on the day alone.
bool sameOccurrence(const IcalTime& t, CalMin occLocal, bool eventAllDay) {
  if (t.kind == ICAL_DATE || eventAllDay) return cal_day_of(ical_local(t)) == cal_day_of(occLocal);
  return ical_local(t) == occLocal;
}

void addOcc(BuildCtx& c, CalMin startLocal, CalMin endLocal, bool allDay, uint32_t idx) {
  if (c.out->size() >= c.maxOcc) {
    c.stats->droppedOverCap++;
    return;
  }
  CalOccurrence o;
  o.start = startLocal;
  o.end = endLocal < startLocal ? startLocal : endLocal;
  o.allDay = allDay;
  o.eventIdx = idx;
  c.out->push_back(o);
}

void onOccurrence(CalMin occFrame, void* p) {
  BuildCtx& c = *(BuildCtx*)p;
  const IcalEvent& ev = *c.ev;
  bool allDay = ev.start.kind == ICAL_DATE;
  CalMin startLocal = c.utcFrame ? cal_utc_to_local(occFrame) : occFrame;
  CalMin endLocal = c.utcFrame ? cal_utc_to_local(occFrame + c.frameDur) : occFrame + c.frameDur;

  for (uint32_t k = 0; k < ev.exCount; k++)
    if (sameOccurrence((*c.exdates)[ev.exFirst + k], startLocal, allDay)) return;

  for (uint32_t oi : *c.overrides) {
    const IcalEvent& o = (*c.events)[oi];
    if (strcmp(o.uid, ev.uid) == 0 && sameOccurrence(o.recurrenceId, startLocal, allDay)) return;
  }
  addOcc(c, startLocal, endLocal, allDay, c.idx);
}

// Length of the event measured on its own clock (UTC or local wall clock).
int32_t frameDuration(const IcalEvent& e) {
  if (e.end.valid) {
    CalMin d;
    if (e.end.kind == e.start.kind || (e.end.kind != ICAL_UTC && e.start.kind != ICAL_UTC))
      d = e.end.t - e.start.t;
    else
      d = ical_local(e.end) - ical_local(e.start);
    return d > 0 ? (int32_t)d : 0;
  }
  if (e.durationMin >= 0) return e.durationMin;
  return e.start.kind == ICAL_DATE ? (int32_t)MIN_PER_DAY : 0;
}

bool overlapsLocal(CalMin s, CalMin e, CalMin from, CalMin to) {
  if (s >= to) return false;
  if (e <= s) return s >= from;   // zero-length: must start inside
  return e > from;
}

}  // namespace

void cal_build(const std::vector<IcalEvent>& events, const std::vector<IcalTime>& exdates,
               CalMin winFrom, CalMin winTo, size_t maxOccurrences,
               std::vector<CalOccurrence>& out, CalBuildStats& stats) {
  out.clear();
  stats = CalBuildStats();

  std::vector<uint32_t> overrides;
  for (uint32_t i = 0; i < events.size(); i++)
    if (events[i].recurrenceId.valid) overrides.push_back(i);

  BuildCtx c;
  c.events = &events;
  c.exdates = &exdates;
  c.overrides = &overrides;
  c.out = &out;
  c.maxOcc = maxOccurrences;
  c.stats = &stats;

  for (uint32_t i = 0; i < events.size(); i++) {
    const IcalEvent& ev = events[i];
    bool allDay = ev.start.kind == ICAL_DATE;
    CalMin startLocal = ical_local(ev.start);
    CalMin endLocal = ical_event_end_local(ev);

    if (ev.recurrenceId.valid) {   // a moved/changed single date
      if (!ev.cancelled && overlapsLocal(startLocal, endLocal, winFrom, winTo))
        addOcc(c, startLocal, endLocal, allDay, i);
      continue;
    }
    if (ev.cancelled) continue;

    c.ev = &ev;
    c.idx = i;
    c.utcFrame = ev.start.kind == ICAL_UTC;
    c.frameDur = frameDuration(ev);

    if (!ev.rrule[0]) {
      // Single event: same path as an occurrence, so EXDATE quirks behave.
      if (overlapsLocal(startLocal, endLocal, winFrom, winTo)) onOccurrence(ev.start.t, &c);
      continue;
    }

    RRule r;
    if (!rrule_parse(ev.rrule, r)) stats.unsupportedRules++;

    CalMin untilFrame = CALMIN_NONE;
    if (r.until.valid) {
      if (r.until.kind == ICAL_DATE && !allDay) {
        untilFrame = r.until.t + MIN_PER_DAY - 1;   // whole of that day
        if (c.utcFrame) untilFrame = cal_local_to_utc(untilFrame);
      } else if (c.utcFrame) {
        untilFrame = r.until.kind == ICAL_UTC ? r.until.t : cal_local_to_utc(r.until.t);
      } else {
        untilFrame = r.until.kind == ICAL_UTC ? cal_utc_to_local(r.until.t) : r.until.t;
      }
    }
    CalMin from = c.utcFrame ? cal_local_to_utc(winFrom) : winFrom;
    CalMin to = c.utcFrame ? cal_local_to_utc(winTo) : winTo;
    if (!rrule_expand(r, ev.start.t, c.frameDur, untilFrame, from, to, onOccurrence, &c))
      stats.runawayRules++;
  }

  std::sort(out.begin(), out.end(), [&](const CalOccurrence& a, const CalOccurrence& b) {
    if (a.start != b.start) return a.start < b.start;
    if (a.allDay != b.allDay) return a.allDay;   // all-day first on the same start
    int s = strcmp(events[a.eventIdx].summary, events[b.eventIdx].summary);
    if (s != 0) return s < 0;
    return a.end < b.end;
  });
  stats.occurrences = (uint32_t)out.size();
}
