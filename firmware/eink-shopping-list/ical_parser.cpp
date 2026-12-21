#include "ical_parser.h"
#include "rrule.h"
#include <string.h>
#include <strings.h>
#include <ctype.h>

// Longest line kept. Real-world lines that are longer are DESCRIPTIONs or
// attendee lists, which are ignored anyway; anything we use is far shorter.
static const size_t MAX_LINE = 1024;

// ---------------------------------------------------------------------------
// Value parsing

static bool digits(const std::string& s, size_t pos, size_t n, int& out) {
  if (pos + n > s.size()) return false;
  int v = 0;
  for (size_t i = pos; i < pos + n; i++) {
    if (!isdigit((unsigned char)s[i])) return false;
    v = v * 10 + (s[i] - '0');
  }
  out = v;
  return true;
}

IcalTime ical_parse_time(const std::string& value, bool valueIsDate) {
  IcalTime t;
  int y, mo, d;
  if (!digits(value, 0, 4, y) || !digits(value, 4, 2, mo) || !digits(value, 6, 2, d)) return t;
  if (mo < 1 || mo > 12 || d < 1 || d > cal_days_in_month(y, mo)) return t;
  int64_t day = cal_days_from_civil(y, mo, d);
  if (value.size() == 8 || valueIsDate) {
    t.t = day * MIN_PER_DAY;
    t.kind = ICAL_DATE;
    t.valid = true;
    return t;
  }
  int hh, mm, ss;
  if (value.size() < 15 || value[8] != 'T' || !digits(value, 9, 2, hh) ||
      !digits(value, 11, 2, mm) || !digits(value, 13, 2, ss) || hh > 23 || mm > 59) {
    return t;
  }
  t.t = day * MIN_PER_DAY + hh * 60 + mm;   // seconds dropped: display is per minute
  t.kind = (value.size() >= 16 && (value[15] == 'Z' || value[15] == 'z')) ? ICAL_UTC : ICAL_LOCAL;
  t.valid = true;
  return t;
}

int32_t ical_parse_duration(const std::string& v) {
  size_t i = 0;
  bool neg = false;
  if (i < v.size() && (v[i] == '+' || v[i] == '-')) neg = v[i++] == '-';
  if (i >= v.size() || v[i] != 'P') return -1;
  i++;
  int64_t total = 0;
  bool inTime = false, any = false;
  while (i < v.size()) {
    if (v[i] == 'T') { inTime = true; i++; continue; }
    int64_t n = 0;
    size_t start = i;
    while (i < v.size() && isdigit((unsigned char)v[i])) n = n * 10 + (v[i++] - '0');
    if (i == start || i >= v.size()) return -1;
    char unit = v[i++];
    if (!inTime && unit == 'W') total += n * 7 * MIN_PER_DAY;
    else if (!inTime && unit == 'D') total += n * MIN_PER_DAY;
    else if (inTime && unit == 'H') total += n * 60;
    else if (inTime && unit == 'M') total += n;
    else if (inTime && unit == 'S') total += n / 60;
    else return -1;
    any = true;
  }
  if (!any || neg) return -1;   // a negative length makes no sense for an event
  return (int32_t)total;
}

CalMin ical_local(const IcalTime& t) {
  return t.kind == ICAL_UTC ? cal_utc_to_local(t.t) : t.t;
}

CalMin ical_event_end_local(const IcalEvent& e) {
  if (e.end.valid) {
    CalMin end = ical_local(e.end);
    CalMin start = ical_local(e.start);
    return end >= start ? end : start;
  }
  if (e.durationMin >= 0) {
    // DURATION is added on the event's own clock, then converted.
    IcalTime t = e.start;
    t.t += e.durationMin;
    return ical_local(t);
  }
  return ical_local(e.start) + (e.start.kind == ICAL_DATE ? MIN_PER_DAY : 0);
}

// ---------------------------------------------------------------------------
// Title cleaning

static const char* const LATIN1_ASCII[64] = {
  // U+00C0 .. U+00FF
  "A", "A", "A", "A", "A", "A", "AE", "C", "E", "E", "E", "E", "I", "I", "I", "I",
  "D", "N", "O", "O", "O", "O", "O", "x", "O", "U", "U", "U", "U", "Y", "Th", "ss",
  "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",
  "d", "n", "o", "o", "o", "o", "o", "/", "o", "u", "u", "u", "u", "y", "th", "y",
};

static const char* asciiFor(uint32_t cp) {
  if (cp >= 0xC0 && cp <= 0xFF) return LATIN1_ASCII[cp - 0xC0];
  switch (cp) {
    case 0x00A0: return " ";                       // non-breaking space
    case 0x2018: case 0x2019: case 0x201B: case 0x2032: return "'";
    case 0x201C: case 0x201D: case 0x2033: return "\"";
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2212: return "-";
    case 0x2026: return "...";
    case 0x2022: case 0x00B7: return "*";
    case 0x0152: return "OE";
    case 0x0153: return "oe";
    case 0x0160: return "S";
    case 0x0161: return "s";
    case 0x017D: return "Z";
    case 0x017E: return "z";
    case 0x0178: return "Y";
    case 0x00B0: return "deg";
    case 0x00BD: return "1/2";
    case 0x00BC: return "1/4";
    case 0x00BE: return "3/4";
    case 0x00D7: return "x";
    default: return "";   // emoji, symbols, other scripts: dropped
  }
}

void ical_clean_text(const std::string& in, char* out, size_t outSize) {
  if (outSize == 0) return;
  size_t o = 0;
  bool lastSpace = true;   // also trims leading spaces
  auto put = [&](const char* s) {
    for (; *s; s++) {
      char c = *s;
      if (c == ' ') {
        if (lastSpace) continue;
        lastSpace = true;
      } else {
        lastSpace = false;
      }
      if (o + 1 < outSize) out[o++] = c;
    }
  };

  for (size_t i = 0; i < in.size();) {
    unsigned char c = (unsigned char)in[i];
    if (c == '\\' && i + 1 < in.size()) {          // iCal text escapes
      char n = in[i + 1];
      if (n == 'n' || n == 'N') put(" ");
      else { char s[2] = {n, 0}; put(s); }
      i += 2;
      continue;
    }
    if (c < 0x80) {
      char s[2] = {(char)(c >= 0x20 && c != 0x7F ? c : ' '), 0};
      put(s);
      i++;
      continue;
    }
    // UTF-8 sequence -> code point (invalid bytes are skipped one at a time)
    int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
    if (len == 0 || i + len > in.size()) { i++; continue; }
    uint32_t cp = c & (0x7F >> len);
    bool ok = true;
    for (int k = 1; k < len; k++) {
      unsigned char cc = (unsigned char)in[i + k];
      if ((cc & 0xC0) != 0x80) { ok = false; break; }
      cp = (cp << 6) | (cc & 0x3F);
    }
    if (!ok) { i++; continue; }
    put(asciiFor(cp));
    i += len;
  }
  while (o > 0 && out[o - 1] == ' ') o--;
  out[o] = 0;
}

// ---------------------------------------------------------------------------
// Streaming

void IcalParser::begin(CalMin keepFrom, CalMin keepTo, const char* boardTz, size_t maxEvents) {
  keepFrom_ = keepFrom;
  keepTo_ = keepTo;
  boardTz_ = boardTz ? boardTz : "";
  maxEvents_ = maxEvents;
  events.clear();
  exdates.clear();
  stats = IcalStats();
  line_.clear();
  line_.reserve(MAX_LINE);
  lineReady_ = false;
  lastWasCR_ = false;
  atLineStart_ = true;
  truncated_ = false;
  inEvent_ = false;
  nestedDepth_ = 0;
}

void IcalParser::feed(const char* data, size_t len) {
  stats.bytes += len;
  for (size_t i = 0; i < len; i++) onChar(data[i]);
}

void IcalParser::finish() {
  if (lineReady_ || !line_.empty()) {
    onLine(line_);
    line_.clear();
    lineReady_ = false;
  }
}

void IcalParser::onChar(char c) {
  if (c == '\n' || c == '\r') {
    // CRLF, lone LF and lone CR all end a line; the LF of a CRLF is ignored.
    if (c == '\n' && lastWasCR_) { lastWasCR_ = false; return; }
    lastWasCR_ = (c == '\r');
    if (lineReady_) {             // previous line had nothing after it - empty line
      onLine(line_);
      line_.clear();
    }
    lineReady_ = true;
    atLineStart_ = true;
    return;
  }
  lastWasCR_ = false;
  if (atLineStart_) {
    atLineStart_ = false;
    if (lineReady_) {
      if (c == ' ' || c == '\t') {   // folded: continues the previous line
        lineReady_ = false;
        return;                      // the fold space itself is dropped
      }
      onLine(line_);                 // previous line is complete
      line_.clear();
      lineReady_ = false;
      truncated_ = false;
    }
  }
  if (line_.size() < MAX_LINE) {
    line_ += c;
  } else if (!truncated_) {
    truncated_ = true;
    stats.longLines++;
  }
}

void IcalParser::onLine(const std::string& line) {
  truncated_ = false;
  if (line.empty()) return;
  // NAME[;PARAM=VALUE...]:VALUE - the first ':' outside double quotes ends
  // the name and parameters.
  bool quoted = false;
  size_t colon = std::string::npos;
  for (size_t i = 0; i < line.size(); i++) {
    if (line[i] == '"') quoted = !quoted;
    else if (line[i] == ':' && !quoted) { colon = i; break; }
  }
  if (colon == std::string::npos) return;
  size_t semi = line.find(';');
  size_t nameEnd = (semi != std::string::npos && semi < colon) ? semi : colon;
  std::string name = line.substr(0, nameEnd);
  for (auto& ch : name) ch = (char)toupper((unsigned char)ch);
  std::string params = nameEnd < colon ? line.substr(nameEnd + 1, colon - nameEnd - 1) : "";
  std::string value = line.substr(colon + 1);
  onProperty(name, params, value);
}

// Value of a parameter ("TZID", "VALUE") from "TZID=Australia/Melbourne;VALUE=DATE".
static std::string paramValue(const std::string& params, const char* key) {
  size_t klen = strlen(key);
  size_t i = 0;
  while (i < params.size()) {
    size_t end = i;
    bool quoted = false;
    while (end < params.size() && (quoted || params[end] != ';')) {
      if (params[end] == '"') quoted = !quoted;
      end++;
    }
    if (end - i > klen && params[i + klen] == '=' && strncasecmp(params.c_str() + i, key, klen) == 0) {
      std::string v = params.substr(i + klen + 1, end - i - klen - 1);
      if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
      return v;
    }
    i = end + 1;
  }
  return "";
}

static bool isUtcName(const std::string& tz) {
  return tz == "UTC" || tz == "Etc/UTC" || tz == "GMT" || tz == "Etc/GMT" || tz == "Z";
}

static void copyStr(char* dst, size_t size, const std::string& src) {
  size_t n = src.size() < size - 1 ? src.size() : size - 1;
  memcpy(dst, src.data(), n);
  dst[n] = 0;
}

bool IcalParser::isBoardZone(const std::string& tzid) const {
  // boardTz_ is a space-separated list of names for the board's zone.
  size_t i = 0;
  while (i < boardTz_.size()) {
    size_t sp = boardTz_.find(' ', i);
    size_t len = (sp == std::string::npos ? boardTz_.size() : sp) - i;
    if (len == tzid.size() && boardTz_.compare(i, len, tzid) == 0) return true;
    if (sp == std::string::npos) break;
    i = sp + 1;
  }
  return false;
}

void IcalParser::onProperty(const std::string& name, const std::string& params,
                            const std::string& value) {
  if (name == "BEGIN" && !inEvent_ && strcasecmp(value.c_str(), "VCALENDAR") == 0) {
    stats.sawCalendar = true;
    return;
  }
  if (name == "BEGIN") {
    if (inEvent_) { nestedDepth_++; return; }
    if (strcasecmp(value.c_str(), "VEVENT") == 0) {
      inEvent_ = true;
      nestedDepth_ = 0;
      cur_ = IcalEvent{};   // value-init: zeroes the text fields too
      cur_.durationMin = -1;
      curEx_.clear();
      curOtherTz_ = false;
    }
    return;
  }
  if (name == "END") {
    if (!inEvent_) return;
    if (nestedDepth_ > 0) { nestedDepth_--; return; }
    if (strcasecmp(value.c_str(), "VEVENT") == 0) endEvent();
    return;
  }
  if (!inEvent_ || nestedDepth_ > 0) return;   // VALARM etc. have their own SUMMARY

  bool isTime = name == "DTSTART" || name == "DTEND" || name == "RECURRENCE-ID" || name == "EXDATE";
  if (isTime) {
    bool valueIsDate = strcasecmp(paramValue(params, "VALUE").c_str(), "DATE") == 0;
    std::string tzid = paramValue(params, "TZID");
    bool tzIsUtc = !tzid.empty() && isUtcName(tzid);
    if (!tzid.empty() && !tzIsUtc && !isBoardZone(tzid)) curOtherTz_ = true;

    // EXDATE may list several values separated by commas.
    size_t start = 0;
    while (start <= value.size()) {
      size_t comma = value.find(',', start);
      std::string one = value.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
      IcalTime t = ical_parse_time(one, valueIsDate);
      if (t.valid && tzIsUtc && t.kind == ICAL_LOCAL) t.kind = ICAL_UTC;
      if (t.valid) {
        if (name == "DTSTART") cur_.start = t;
        else if (name == "DTEND") cur_.end = t;
        else if (name == "RECURRENCE-ID") cur_.recurrenceId = t;
        else curEx_.push_back(t);
      }
      if (name != "EXDATE" || comma == std::string::npos) break;
      start = comma + 1;
    }
    return;
  }
  if (name == "UID") copyStr(cur_.uid, sizeof(cur_.uid), value);
  else if (name == "SUMMARY") ical_clean_text(value, cur_.summary, sizeof(cur_.summary));
  else if (name == "RRULE") copyStr(cur_.rrule, sizeof(cur_.rrule), value);
  else if (name == "DURATION") cur_.durationMin = ical_parse_duration(value);
  else if (name == "STATUS") cur_.cancelled = strcasecmp(value.c_str(), "CANCELLED") == 0;
}

bool IcalParser::keepCurrent() {
  if (!cur_.start.valid) return false;
  CalMin start = ical_local(cur_.start);
  CalMin end = ical_event_end_local(cur_);

  if (cur_.recurrenceId.valid) {
    // A changed/cancelled single date of a repeating event: needed if
    // either its original date or its new time touches the window, so the
    // original can be hidden and the new one shown.
    CalMin orig = ical_local(cur_.recurrenceId);
    bool origIn = orig >= keepFrom_ - MIN_PER_DAY && orig < keepTo_ + MIN_PER_DAY;
    bool newIn = end > keepFrom_ && start < keepTo_;
    return origIn || newIn;
  }
  if (cur_.cancelled) return false;

  if (cur_.rrule[0]) {
    if (start >= keepTo_) return false;          // series starts after the window
    RRule r;
    rrule_parse(cur_.rrule, r);
    if (!r.supported) return end > keepFrom_;    // shown once only - see rrule.h
    CalMin untilFrame = CALMIN_NONE;
    if (r.until.valid) {
      // UNTIL in the event's own frame (see rrule_expand)
      if (cur_.start.kind == ICAL_UTC) untilFrame = r.until.kind == ICAL_UTC ? r.until.t : cal_local_to_utc(r.until.t);
      else untilFrame = r.until.kind == ICAL_UTC ? cal_utc_to_local(r.until.t) : r.until.t;
    }
    CalMin lastStart = rrule_series_end_bound(r, cur_.start.t, untilFrame);
    if (lastStart == CALMIN_NONE) return true;
    if (cur_.start.kind == ICAL_UTC) lastStart = cal_utc_to_local(lastStart);
    return lastStart + (end - start) + MIN_PER_DAY > keepFrom_;
  }
  return end > keepFrom_ && start < keepTo_;
}

void IcalParser::endEvent() {
  inEvent_ = false;
  stats.eventsSeen++;
  if (!keepCurrent()) return;
  if (events.size() >= maxEvents_) {
    stats.droppedOverCap++;
    return;
  }
  if (curOtherTz_) stats.otherTzEvents++;
  cur_.exFirst = (uint32_t)exdates.size();
  cur_.exCount = (uint32_t)curEx_.size();
  exdates.insert(exdates.end(), curEx_.begin(), curEx_.end());
  events.push_back(cur_);
  stats.eventsKept++;
}
