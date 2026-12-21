#include "rrule.h"
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <algorithm>
#include <vector>

// ---------------------------------------------------------------------------
// Parsing

static int weekdayCode(const char* s) {
  static const char* codes[] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
  for (int i = 0; i < 7; i++)
    if (strncasecmp(s, codes[i], 2) == 0) return i;
  return -1;
}

static void unsupported(RRule& r, const char* why) {
  if (r.supported) {
    r.supported = false;
    strncpy(r.unsupportedWhy, why, sizeof(r.unsupportedWhy) - 1);
    r.unsupportedWhy[sizeof(r.unsupportedWhy) - 1] = 0;
  }
}

// Splits "a,b,c" and calls f(item) for each; f returns false to reject.
template <typename F>
static bool forEachItem(const std::string& list, F f) {
  size_t i = 0;
  while (i <= list.size()) {
    size_t comma = list.find(',', i);
    std::string item = list.substr(i, comma == std::string::npos ? std::string::npos : comma - i);
    if (item.empty() || !f(item)) return false;
    if (comma == std::string::npos) break;
    i = comma + 1;
  }
  return true;
}

static bool parseInt(const std::string& s, int& out) {
  if (s.empty()) return false;
  char* end = nullptr;
  long v = strtol(s.c_str(), &end, 10);
  if (*end != 0) return false;
  out = (int)v;
  return true;
}

bool rrule_parse(const char* text, RRule& r) {
  r = RRule();
  r.supported = true;
  std::string s(text);
  size_t i = 0;
  while (i < s.size()) {
    size_t semi = s.find(';', i);
    std::string part = s.substr(i, semi == std::string::npos ? std::string::npos : semi - i);
    i = semi == std::string::npos ? s.size() : semi + 1;
    if (part.empty()) continue;
    size_t eq = part.find('=');
    if (eq == std::string::npos) { unsupported(r, "bad part"); continue; }
    std::string key = part.substr(0, eq), val = part.substr(eq + 1);
    for (auto& c : key) c = (char)toupper((unsigned char)c);

    if (key == "FREQ") {
      if (strcasecmp(val.c_str(), "DAILY") == 0) r.freq = RR_DAILY;
      else if (strcasecmp(val.c_str(), "WEEKLY") == 0) r.freq = RR_WEEKLY;
      else if (strcasecmp(val.c_str(), "MONTHLY") == 0) r.freq = RR_MONTHLY;
      else if (strcasecmp(val.c_str(), "YEARLY") == 0) r.freq = RR_YEARLY;
      else unsupported(r, "FREQ");
    } else if (key == "INTERVAL") {
      if (!parseInt(val, r.interval) || r.interval < 1 || r.interval > 1000) unsupported(r, "INTERVAL");
    } else if (key == "COUNT") {
      if (!parseInt(val, r.count) || r.count < 1) unsupported(r, "COUNT");
    } else if (key == "UNTIL") {
      r.until = ical_parse_time(val, false);
      if (!r.until.valid) unsupported(r, "UNTIL");
    } else if (key == "WKST") {
      int wd = val.size() == 2 ? weekdayCode(val.c_str()) : -1;
      if (wd < 0) unsupported(r, "WKST"); else r.wkst = wd;
    } else if (key == "BYDAY") {
      bool ok = forEachItem(val, [&](const std::string& item) {
        if (r.byDayN >= sizeof(r.byDayOrd)) return false;
        if (item.size() < 2) return false;
        int wd = weekdayCode(item.c_str() + item.size() - 2);
        if (wd < 0) return false;
        int ord = 0;
        std::string num = item.substr(0, item.size() - 2);
        if (!num.empty()) {
          if (num[0] == '+') num = num.substr(1);
          if (!parseInt(num, ord) || ord == 0 || ord < -53 || ord > 53) return false;
        }
        r.byDayOrd[r.byDayN] = (int8_t)ord;
        r.byDayWd[r.byDayN] = (uint8_t)wd;
        r.byDayN++;
        return true;
      });
      if (!ok) unsupported(r, "BYDAY");
    } else if (key == "BYMONTHDAY") {
      bool ok = forEachItem(val, [&](const std::string& item) {
        int v;
        if (r.byMonthDayN >= sizeof(r.byMonthDay)) return false;
        if (!parseInt(item, v) || v == 0 || v < -31 || v > 31) return false;
        r.byMonthDay[r.byMonthDayN++] = (int8_t)v;
        return true;
      });
      if (!ok) unsupported(r, "BYMONTHDAY");
    } else if (key == "BYMONTH") {
      bool ok = forEachItem(val, [&](const std::string& item) {
        int v;
        if (!parseInt(item, v) || v < 1 || v > 12) return false;
        r.byMonthMask |= (uint16_t)(1u << v);
        return true;
      });
      if (!ok) unsupported(r, "BYMONTH");
    } else if (key == "BYSETPOS") {
      bool ok = forEachItem(val, [&](const std::string& item) {
        int v;
        if (r.bySetPosN >= sizeof(r.bySetPos) / sizeof(r.bySetPos[0])) return false;
        if (!parseInt(item, v) || v == 0 || v < -366 || v > 366) return false;
        r.bySetPos[r.bySetPosN++] = (int16_t)v;
        return true;
      });
      if (!ok) unsupported(r, "BYSETPOS");
    } else if (key.compare(0, 2, "X-") == 0) {
      // vendor extension: ignore
    } else {
      // BYHOUR, BYMINUTE, BYSECOND, BYWEEKNO, BYYEARDAY, RSCALE, SKIP...
      char why[24];
      snprintf(why, sizeof(why), "%s", key.c_str());
      unsupported(r, why);
    }
  }

  if (r.freq == RR_NONE) unsupported(r, "no FREQ");
  if (r.count > 0 && r.until.valid) unsupported(r, "COUNT+UNTIL");
  bool anyOrdinal = false;
  for (int k = 0; k < r.byDayN; k++) anyOrdinal |= r.byDayOrd[k] != 0;
  if (anyOrdinal && (r.freq == RR_DAILY || r.freq == RR_WEEKLY)) unsupported(r, "BYDAY ordinal");
  // "the 20th Monday of the year" - only valid with no BYMONTH; rare.
  if (anyOrdinal && r.freq == RR_YEARLY && r.byMonthMask == 0) unsupported(r, "yearly ordinal");
  if (r.byMonthDayN > 0 && r.freq == RR_WEEKLY) unsupported(r, "weekly BYMONTHDAY");
  return r.supported;
}

// ---------------------------------------------------------------------------
// Expansion

static bool monthInMask(const RRule& r, int m) {
  return r.byMonthMask == 0 || (r.byMonthMask & (1u << m));
}

static bool weekdayInByDay(const RRule& r, int wd) {
  for (int k = 0; k < r.byDayN; k++)
    if (r.byDayWd[k] == wd) return true;
  return false;
}

static bool monthDayMatches(const RRule& r, int y, int m, int d) {
  int dim = cal_days_in_month(y, m);
  for (int k = 0; k < r.byMonthDayN; k++) {
    int md = r.byMonthDay[k];
    int want = md > 0 ? md : dim + md + 1;
    if (want == d) return true;
  }
  return false;
}

// Candidate days (days since 1970) in one month, sorted and unique.
static void monthCandidates(const RRule& r, int y, int m, int defaultMday, std::vector<int64_t>& out) {
  int dim = cal_days_in_month(y, m);
  int64_t first = cal_days_from_civil(y, m, 1);
  int64_t last = first + dim - 1;
  size_t before = out.size();

  if (r.byDayN > 0) {
    for (int k = 0; k < r.byDayN; k++) {
      int wd = r.byDayWd[k];
      int ord = r.byDayOrd[k];
      int64_t firstWd = first + ((wd - cal_weekday(first) + 7) % 7);
      int64_t lastWd = last - ((cal_weekday(last) - wd + 7) % 7);
      if (ord == 0) {
        for (int64_t d = firstWd; d <= last; d += 7) out.push_back(d);
      } else if (ord > 0) {
        int64_t d = firstWd + (int64_t)(ord - 1) * 7;
        if (d <= last) out.push_back(d);
      } else {
        int64_t d = lastWd + (int64_t)(ord + 1) * 7;
        if (d >= first) out.push_back(d);
      }
    }
    if (r.byMonthDayN > 0) {   // both given: a day must match both
      size_t w = before;
      for (size_t k = before; k < out.size(); k++) {
        int yy, mm, dd;
        cal_civil_from_days(out[k], yy, mm, dd);
        if (monthDayMatches(r, y, m, dd)) out[w++] = out[k];
      }
      out.resize(w);
    }
  } else if (r.byMonthDayN > 0) {
    for (int k = 0; k < r.byMonthDayN; k++) {
      int md = r.byMonthDay[k];
      int d = md > 0 ? md : dim + md + 1;
      if (d >= 1 && d <= dim) out.push_back(first + d - 1);   // e.g. 31st skipped in short months
    }
  } else if (defaultMday <= dim) {
    out.push_back(first + defaultMday - 1);
  }
  std::sort(out.begin() + before, out.end());
  out.erase(std::unique(out.begin() + before, out.end()), out.end());
}

// All candidate days of period p (sorted, unique, BYSETPOS applied), and the
// first day of that period. Periods are counted from DTSTART's period.
static void periodCandidates(const RRule& r, int64_t day0, int64_t p, std::vector<int64_t>& out,
                             int64_t& periodStart) {
  out.clear();
  int y0, m0, d0;
  cal_civil_from_days(day0, y0, m0, d0);
  int wd0 = cal_weekday(day0);

  switch (r.freq) {
    case RR_DAILY: {
      int64_t d = day0 + p * r.interval;
      periodStart = d;
      int y, m, dd;
      cal_civil_from_days(d, y, m, dd);
      if (!monthInMask(r, m)) break;
      if (r.byMonthDayN > 0 && !monthDayMatches(r, y, m, dd)) break;
      if (r.byDayN > 0 && !weekdayInByDay(r, cal_weekday(d))) break;
      out.push_back(d);
      break;
    }
    case RR_WEEKLY: {
      int64_t ws0 = day0 - ((wd0 - r.wkst + 7) % 7);
      int64_t ws = ws0 + p * 7 * r.interval;
      periodStart = ws;
      for (int k = 0; k < 7; k++) {
        int64_t d = ws + k;
        int wd = cal_weekday(d);
        if (r.byDayN > 0 ? !weekdayInByDay(r, wd) : wd != wd0) continue;
        int y, m, dd;
        cal_civil_from_days(d, y, m, dd);
        if (!monthInMask(r, m)) continue;
        out.push_back(d);
      }
      break;
    }
    case RR_MONTHLY: {
      int64_t idx = (int64_t)y0 * 12 + (m0 - 1) + p * r.interval;
      int y = (int)(idx / 12), m = (int)(idx % 12) + 1;
      periodStart = cal_days_from_civil(y, m, 1);
      if (!monthInMask(r, m)) break;
      monthCandidates(r, y, m, d0, out);
      break;
    }
    case RR_YEARLY: {
      int y = (int)(y0 + p * r.interval);
      periodStart = cal_days_from_civil(y, 1, 1);
      bool allMonths = r.byMonthMask == 0 && (r.byDayN > 0 || r.byMonthDayN > 0);
      for (int m = 1; m <= 12; m++) {
        bool use = r.byMonthMask ? (r.byMonthMask & (1u << m)) != 0 : (allMonths || m == m0);
        if (use) monthCandidates(r, y, m, d0, out);
      }
      break;
    }
    default:
      periodStart = day0;
      break;
  }

  if (r.bySetPosN > 0 && !out.empty()) {
    std::vector<int64_t> picked;
    int n = (int)out.size();
    for (int k = 0; k < r.bySetPosN; k++) {
      int pos = r.bySetPos[k];
      int idx = pos > 0 ? pos - 1 : n + pos;
      if (idx >= 0 && idx < n) picked.push_back(out[idx]);
    }
    std::sort(picked.begin(), picked.end());
    picked.erase(std::unique(picked.begin(), picked.end()), picked.end());
    out.swap(picked);
  }
}

// First period index worth generating when there's no COUNT: every period
// before it ends before `thresholdDay`, so none of its dates can matter.
static int64_t firstUsefulPeriod(const RRule& r, int64_t day0, int64_t thresholdDay) {
  if (thresholdDay <= day0) return 0;
  int y0, m0, d0, yt, mt, dt;
  cal_civil_from_days(day0, y0, m0, d0);
  cal_civil_from_days(thresholdDay, yt, mt, dt);
  int64_t p = 0;
  switch (r.freq) {
    case RR_DAILY: p = (thresholdDay - day0) / r.interval; break;
    case RR_WEEKLY: {
      int64_t ws0 = day0 - ((cal_weekday(day0) - r.wkst + 7) % 7);
      p = (thresholdDay - ws0 - 7) / (7 * r.interval);
      break;
    }
    case RR_MONTHLY: {
      int64_t startIdx = (int64_t)y0 * 12 + (m0 - 1);
      int64_t tIdx = (int64_t)yt * 12 + (mt - 1);
      p = (tIdx - 1 - startIdx) / r.interval;
      break;
    }
    case RR_YEARLY: p = (int64_t)(yt - 1 - y0) / r.interval; break;
    default: break;
  }
  return p > 0 ? p : 0;
}

static bool overlaps(CalMin start, int32_t dur, CalMin winFrom, CalMin winTo) {
  if (start >= winTo) return false;
  if (dur <= 0) return start >= winFrom;
  return start + dur > winFrom;
}

bool rrule_expand(const RRule& r, CalMin dtstart, int32_t durationMin, CalMin untilFrame,
                  CalMin winFrom, CalMin winTo, RRuleEmit emit, void* ctx) {
  if (durationMin < 0) durationMin = 0;
  // DTSTART is always the first occurrence.
  if (untilFrame != CALMIN_NONE && dtstart > untilFrame) return true;
  if (overlaps(dtstart, durationMin, winFrom, winTo)) emit(dtstart, ctx);
  if (!r.supported) return true;

  int64_t day0 = cal_day_of(dtstart);
  int tod = cal_minute_of_day(dtstart);
  int produced = 1;

  int64_t p = 0;
  if (r.count < 0) {
    int64_t threshold = cal_day_of(winFrom - durationMin) - 1;
    p = firstUsefulPeriod(r, day0, threshold);
  }

  std::vector<int64_t> days;
  days.reserve(32);
  const int64_t MAX_PERIODS = 200000;
  int emptyRun = 0;
  for (int64_t n = 0; n < MAX_PERIODS; n++, p++) {
    int64_t periodStart;
    periodCandidates(r, day0, p, days, periodStart);
    if (periodStart * MIN_PER_DAY >= winTo) return true;   // everything later is too
    if (days.empty()) {
      if (++emptyRun > 5000) return false;   // rule that never matches
      continue;
    }
    emptyRun = 0;
    for (int64_t d : days) {
      CalMin occ = d * MIN_PER_DAY + tod;
      if (occ <= dtstart) continue;          // before (or is) DTSTART
      if (untilFrame != CALMIN_NONE && occ > untilFrame) return true;
      if (r.count > 0 && produced >= r.count) return true;
      produced++;
      if (occ >= winTo) return true;
      if (overlaps(occ, durationMin, winFrom, winTo)) emit(occ, ctx);
    }
  }
  return false;
}

CalMin rrule_series_end_bound(const RRule& r, CalMin dtstart, CalMin untilFrame) {
  if (!r.supported) return dtstart;
  if (untilFrame != CALMIN_NONE) return untilFrame;
  if (r.count < 0) return CALMIN_NONE;
  // Only bound plain rules where every period is guaranteed a date; rules
  // with filters can skip periods (31st of the month, 5th Friday...), so
  // they're kept rather than risk dropping a live series.
  int64_t periodDays;
  switch (r.freq) {
    case RR_DAILY:
      if (r.byDayN || r.byMonthDayN || r.byMonthMask || r.bySetPosN) return CALMIN_NONE;
      periodDays = 1;
      break;
    case RR_WEEKLY:
      if (r.byMonthMask || r.bySetPosN) return CALMIN_NONE;
      periodDays = 7;
      break;
    default:
      return CALMIN_NONE;
  }
  return dtstart + ((int64_t)r.count * r.interval * periodDays + 7) * MIN_PER_DAY;
}
