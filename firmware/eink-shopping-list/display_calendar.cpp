// Calendar screens: 7-day agenda, month grid, single day.
//
// Layout is in panel pixels (960 x 540). Positions marked "measured" were
// checked against the real fonts with the PC preview harness.
//
// One rule to remember in this file: the font code paints each letter's box
// in the background colour, so (1) text on grey must be drawn with that grey
// as bg, and (2) grid lines are drawn AFTER the text, or letters near a line
// erase it.
#include "display_internal.h"
#include "device_settings.h"
#include <string.h>

static const int MARGIN = 24;
static const int HDR_Y = 10;          // header buttons
static const int HDR_H = 52;
static const int HDR_PAD = 8;         // extra touch slop above/below header buttons
static const int HDR_LINE_Y = 74;
static const int BODY_TOP = 84;
static const int BODY_BOTTOM = 504;
static const int FOOTER_Y = 530;      // baseline
static const int GAP = 16;

static const char* const WD_SHORT[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char* const WD_LONG[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char* const MON_SHORT[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static const char* const MON_LONG[] = {"January", "February", "March", "April", "May", "June", "July",
                                       "August", "September", "October", "November", "December"};

// ---------------------------------------------------------------------------
// Small helpers

void cal_format_clock(CalMin t, char* out, size_t n) {
  int mod = cal_minute_of_day(t);
  int h = mod / 60, m = mod % 60;
#if CALENDAR_24_HOUR
  snprintf(out, n, "%02d:%02d", h, m);
#else
  const char* ap = h < 12 ? "am" : "pm";
  int h12 = h % 12 == 0 ? 12 : h % 12;
  if (m == 0) snprintf(out, n, "%d%s", h12, ap);
  else snprintf(out, n, "%d:%02d%s", h12, m, ap);
#endif
}

static void dayParts(int64_t day, int& y, int& m, int& d, int& wd) {
  cal_civil_from_days(day, y, m, d);
  wd = cal_weekday(day);
}

// Does the item touch this day? Zero-length events count on their start day.
static bool onDay(const CalItem& it, int64_t day) {
  CalMin ds = day * MIN_PER_DAY, de = ds + MIN_PER_DAY;
  if (it.start >= de) return false;
  if (it.end <= it.start) return it.start >= ds;
  return it.end > ds;
}

// The text in the time column for an item on a given day.
static void timeLabel(const CalItem& it, int64_t day, bool range, char* out, size_t n) {
  if (it.allDay) {
    snprintf(out, n, "All day");
    return;
  }
  char a[16], b[16];
  CalMin ds = day * MIN_PER_DAY;
  if (it.start < ds) {                      // started on an earlier day
    cal_format_clock(it.end, b, sizeof b);
    if (it.end >= ds + MIN_PER_DAY) snprintf(out, n, "All day");
    else snprintf(out, n, "to %s", b);
    return;
  }
  cal_format_clock(it.start, a, sizeof a);
  if (range && it.end > it.start) {
    if (cal_day_of(it.end - 1) == day) {
      cal_format_clock(it.end, b, sizeof b);
      snprintf(out, n, "%s - %s", a, b);
    } else {
      int y, m, d, wd;
      dayParts(cal_day_of(it.end - 1), y, m, d, wd);
      cal_format_clock(it.end, b, sizeof b);
      snprintf(out, n, "%s - %s %s", a, WD_SHORT[wd], b);
    }
  } else {
    snprintf(out, n, "%s", a);
  }
}

static void drawFooter(const char* footer) {
  if (!footer || !footer[0]) return;
  String f = display_fit_text(FONT_SMALL, footer, EPD_WIDTH - 2 * MARGIN);
  display_text(FONT_SMALL, f.c_str(), MARGIN, FOOTER_Y, GREY_DARK);
}

// A header button plus its touch area (padded vertically only, so buttons
// side by side never share a tap).
static void headerButton(int x, int w, const char* label, TouchTargetType type) {
  display_button(x, HDR_Y, w, HDR_H, label, FONT_LARGE);
  display_add_target(type, "", x - GAP / 2, HDR_Y - HDR_PAD, w + GAP, HDR_H + 2 * HDR_PAD);
}

static void arrowButton(int x, int w, bool left, bool enabled, TouchTargetType type) {
  uint8_t* fb = display_fb();
  uint8_t c = enabled ? GREY_BLACK : GREY_MID;
  epd_draw_rect(x, HDR_Y, w, HDR_H, c, fb);
  epd_draw_rect(x + 1, HDR_Y + 1, w - 2, HDR_H - 2, c, fb);
  int cx = x + w / 2, cy = HDR_Y + HDR_H / 2;
  if (left) epd_fill_triangle(cx - 10, cy, cx + 8, cy - 14, cx + 8, cy + 14, c, fb);
  else epd_fill_triangle(cx + 10, cy, cx - 8, cy - 14, cx - 8, cy + 14, c, fb);
  if (enabled) display_add_target(type, "", x - GAP / 2, HDR_Y - HDR_PAD, w + GAP, HDR_H + 2 * HDR_PAD);
}

// Right-hand header buttons shared by every calendar screen: [second] [List].
// Returns the x where the free space to their left ends.
static int headerRight(const char* second, int secondW, TouchTargetType secondType) {
  const int LIST_W = 110;   // "List" 68px measured
  int listX = EPD_WIDTH - MARGIN - LIST_W;
  headerButton(listX, LIST_W, "List", TOUCH_CAL_TO_LIST);
  int secondX = listX - GAP - secondW;
  headerButton(secondX, secondW, second, secondType);
  return secondX - GAP;
}

static void headerTitle(const char* title, int maxX) {
  // Large font if it fits, else the medium one, else shortened.
  const GFXfont* f = FONT_LARGE;
  int room = maxX - MARGIN;
  if (display_text_width(f, title) > room) f = FONT_MEDIUM;
  String t = display_fit_text(f, title, room);
  display_text(f, t.c_str(), MARGIN, HDR_Y + (HDR_H + font_cap_height(f)) / 2);
}

// Word-wraps text into lines no wider than maxW. Returns the y after the last line.
static int drawWrapped(const GFXfont* f, const char* text, int x, int y, int maxW, int lineH) {
  String rest = text;
  while (rest.length() > 0) {
    // take as many words as fit
    int cut = rest.length();
    while (display_text_width(f, rest.substring(0, cut).c_str()) > maxW) {
      int sp = -1;
      for (int i = cut - 1; i > 0; i--)
        if (rest[i] == ' ') { sp = i; break; }
      if (sp <= 0) { cut = rest.length(); break; }   // one long word: let fitText cut it
      cut = sp;
    }
    String line = display_fit_text(f, rest.substring(0, cut), maxW);
    display_text(f, line.c_str(), x, y);
    y += lineH;
    rest = rest.substring(cut);
    rest.trim();
  }
  return y;
}

static void drawMessage(const char* message, const char* detail) {
  int y = BODY_TOP + 90;
  display_text(FONT_LARGE, message, MARGIN, y);
  if (detail && detail[0]) drawWrapped(FONT_MEDIUM, detail, MARGIN, y + 60, EPD_WIDTH - 2 * MARGIN, 44);
}

// ---------------------------------------------------------------------------
// Agenda: the next 7 days, one row per day
//
// Every day always gets its own row in the same place, so you can find
// "Thursday" at a glance from across the room. A day's events run left to
// right along its row in the medium font; a day too busy for one line
// switches (on its own) to two lines of the small font, then "+N more".

namespace {

const int AG_LABEL_W = 176;                 // day label column ("Wed 28" in Roboto 18 ~110px)
const int AG_EVENTS_X = MARGIN + AG_LABEL_W + 14;
const int AG_EVENTS_W = 960 - MARGIN - AG_EVENTS_X;   // ~746px
const int AG_SEG_GAP = 30;                  // space between two events on a line
const int AG_TIME_GAP = 10;                 // space between an event's time and title

struct Seg {
  int item;
  bool allDay;
  char time[24];
  int timeW;       // 0 for all-day
  int fixedW;      // everything but the title: time + gap, or chip padding
  String title;    // as drawn (may be shortened)
  int w;           // total width as drawn
};

// Width of an event's title at full length.
int fullTitleW(const CalItem& it, const GFXfont* f) { return display_text_width(f, it.title); }

void buildSegs(const std::vector<CalItem>& items, const std::vector<int>& dayItems, int64_t day,
               const GFXfont* f, std::vector<Seg>& out) {
  out.clear();
  for (int idx : dayItems) {
    Seg sg;
    sg.item = idx;
    const CalItem& it = items[idx];
    sg.allDay = it.allDay;
    if (it.allDay) sg.time[0] = 0;   // all-day: the grey chip says it
    else timeLabel(it, day, false, sg.time, sizeof sg.time);
    sg.timeW = sg.time[0] ? display_text_width(f, sg.time) : 0;
    sg.fixedW = it.allDay ? 16 : sg.timeW + AG_TIME_GAP;
    sg.title = it.title;
    sg.w = sg.fixedW + fullTitleW(it, f);
    out.push_back(sg);
  }
}

// Places a day's events on up to maxLines lines, left to right, at full
// length where possible. Only an event that reaches the end of a line is
// shortened (never below minTitle px of title); otherwise it moves to the
// next line. With reserveMore, the last line keeps room for "+N more".
// Returns how many events were placed.
int placeOnce(const std::vector<CalItem>& items, std::vector<Seg>& segs, const GFXfont* f,
              int maxLines, int minTitle, int moreW, bool reserveMore,
              std::vector<int>& lineOf, std::vector<int>& xOf) {
  int n = (int)segs.size();
  lineOf.assign(n, -1);
  xOf.assign(n, 0);
  int line = 0, end = 0;   // end = right edge of the last event on this line (0 = empty line)
  for (int i = 0; i < n; i++) {
    Seg& sg = segs[i];
    const CalItem& it = items[sg.item];
    for (;;) {
      bool lastLine = line == maxLines - 1;
      int limit = AG_EVENTS_W - ((reserveMore && lastLine && i + 1 < n) ? AG_SEG_GAP + moreW : 0);
      int start = end == 0 ? 0 : end + AG_SEG_GAP;
      int full = sg.fixedW + fullTitleW(it, f);
      int room = limit - start - sg.fixedW;     // pixels left for the title
      if (start + full <= limit) {              // fits at full length
        sg.title = it.title;
        sg.w = full;
      } else if (room >= minTitle || (end == 0 && room > 0)) {   // shorten to fit
        sg.title = display_fit_text(f, it.title, room);
        sg.w = sg.fixedW + display_text_width(f, sg.title.c_str());
      } else if (!lastLine) {                   // next line
        line++;
        end = 0;
        continue;
      } else {
        return i;                               // out of room
      }
      lineOf[i] = line;
      xOf[i] = start;
      end = start + sg.w;
      break;
    }
  }
  return n;
}

// Everything if possible; otherwise as much as fits with "+N more" after it.
int placeSegs(const std::vector<CalItem>& items, std::vector<Seg>& segs, const GFXfont* f,
              int maxLines, int minTitle, std::vector<int>& lineOf, std::vector<int>& xOf) {
  int n = (int)segs.size();
  if (placeOnce(items, segs, f, maxLines, minTitle, 0, false, lineOf, xOf) == n) return n;
  int moreW = display_text_width(f, "+99 more");
  return placeOnce(items, segs, f, maxLines, minTitle, moreW, true, lineOf, xOf);
}

}  // namespace

// ---------------------------------------------------------------------------
// Three-day view: Today / Tomorrow / the day after, one column each, in the
// biggest text that fits - made to be read in passing from across the room.
//
// Each event is its time (grey) above its title (black). Titles wrap onto a
// second line rather than being cut. A day that doesn't fit in the large
// size drops to the medium size (that column only), then ends with "+N more".

namespace {

struct ColStyle {
  const GFXfont* timeFont;
  const GFXfont* titleFont;
  int timeH;      // line height for the time
  int titleH;     // line height for each title line
  int gap;        // space between events
  int maxTitleLines;
};

// Splits text into at most maxLines lines no wider than maxW; the last line
// is shortened with "..." if the text doesn't fit.
std::vector<String> wrapText(const GFXfont* f, const char* text, int maxW, int maxLines) {
  std::vector<String> lines;
  String rest = text;
  rest.trim();
  while (rest.length() > 0 && (int)lines.size() < maxLines) {
    if ((int)lines.size() == maxLines - 1 || display_text_width(f, rest.c_str()) <= maxW) {
      lines.push_back(display_fit_text(f, rest, maxW));
      break;
    }
    // Longest run of whole words that fits.
    int cut = -1;
    for (int i = 1; i < (int)rest.length(); i++) {
      if (rest[i] != ' ') continue;
      if (display_text_width(f, rest.substring(0, i).c_str()) <= maxW) cut = i;
      else break;
    }
    if (cut <= 0) {   // a single word wider than the line: cut it
      lines.push_back(display_fit_text(f, rest, maxW));
      break;
    }
    lines.push_back(rest.substring(0, cut));
    rest = rest.substring(cut);
    rest.trim();
  }
  return lines;
}

// Height a day's events need in a style (all of them).
int columnHeight(const std::vector<CalItem>& items, const std::vector<int>& dayItems, const ColStyle& st,
                 int w) {
  int h = 0;
  for (int idx : dayItems) {
    const CalItem& it = items[idx];
    int lines = (int)wrapText(st.titleFont, it.title, it.allDay ? w - 16 : w, st.maxTitleLines).size();
    h += (it.allDay ? 8 : st.timeH) + lines * st.titleH + st.gap;
  }
  return h;
}

}  // namespace

static void renderThreeDays(const std::vector<CalItem>& items, int64_t firstDay, int numDays,
                            int64_t today) {
  uint8_t* fb = display_fb();
  const int COL_GAP = 24;
  const int colW = (EPD_WIDTH - 2 * MARGIN - (numDays - 1) * COL_GAP) / numDays;   // 288px for 3
  const int HEAD_TOP = BODY_TOP, HEAD_H = 52;
  const int EV_TOP = HEAD_TOP + HEAD_H + 14;
  const int EV_BOTTOM = BODY_BOTTOM;

  const ColStyle LARGE = {FONT_MEDIUM, FONT_LARGE, 34, 46, 14, 2};
  const ColStyle SMALLER = {FONT_SMALL, FONT_MEDIUM, 26, 38, 10, 2};

  for (int d = 0; d < numDays; d++) {
    int64_t day = firstDay + d;
    int x = MARGIN + d * (colW + COL_GAP);
    int yy, mm, dd, wd;
    dayParts(day, yy, mm, dd, wd);

    // --- Column heading: "Today" white on black; others on light grey ---
    char head[24], sub[16];
    if (day == today) snprintf(head, sizeof head, "Today");
    else if (day == today + 1) snprintf(head, sizeof head, "Tomorrow");
    else snprintf(head, sizeof head, "%s", WD_LONG[wd]);
    snprintf(sub, sizeof sub, "%s %d", (day == today || day == today + 1) ? WD_SHORT[wd] : "", dd);
    if (day != today && day != today + 1) snprintf(sub, sizeof sub, "%d %s", dd, MON_SHORT[mm - 1]);
    else snprintf(sub, sizeof sub, "%s %d", WD_SHORT[wd], dd);
    uint8_t band = day == today ? GREY_BLACK : GREY_LIGHT;
    uint8_t ink = day == today ? GREY_WHITE : GREY_BLACK;
    epd_fill_rect(x, HEAD_TOP, colW, HEAD_H, band, fb);
    int base = HEAD_TOP + (HEAD_H + font_cap_height(FONT_LARGE)) / 2;
    display_text(FONT_LARGE, head, x + 10, base, ink, band);
    int subW = display_text_width(FONT_SMALL, sub);
    // The date goes on the right if it fits beside the heading ("Tomorrow"
    // is too long for it - and needs no date anyway).
    if (10 + display_text_width(FONT_LARGE, head) + 16 + subW + 10 <= colW)
      display_text(FONT_SMALL, sub, x + colW - subW - 10, base, ink, band);

    // --- Events ---
    std::vector<int> dayItems;
    for (size_t i = 0; i < items.size(); i++)
      if (onDay(items[i], day)) dayItems.push_back((int)i);
    if (dayItems.empty()) {
      display_text(FONT_LARGE, "Nothing on", x + 6, EV_TOP + font_cap_height(FONT_LARGE) + 6, GREY_MID);
      continue;
    }

    const ColStyle& st = columnHeight(items, dayItems, LARGE, colW) <= EV_BOTTOM - EV_TOP ? LARGE : SMALLER;
    int y = EV_TOP;
    int moreH = st.titleH;   // room kept for "+N more"
    for (size_t k = 0; k < dayItems.size(); k++) {
      const CalItem& it = items[dayItems[k]];
      std::vector<String> lines = wrapText(st.titleFont, it.title, it.allDay ? colW - 16 : colW, st.maxTitleLines);
      int h = (it.allDay ? 8 : st.timeH) + (int)lines.size() * st.titleH;
      bool lastOne = k + 1 == dayItems.size();
      if (y + h > EV_BOTTOM - (lastOne ? 0 : moreH)) {
        char m[24];
        snprintf(m, sizeof m, "+%u more", (unsigned)(dayItems.size() - k));
        display_text(st.titleFont, m, x + 6, y + font_cap_height(st.titleFont) + 4, GREY_DARK);
        break;
      }
      int capT = font_cap_height(st.titleFont);
      if (it.allDay) {
        // All-day: title on a grey chip, no time line.
        int chipH = (int)lines.size() * st.titleH + 8;
        epd_fill_rect(x, y, colW, chipH, GREY_LIGHT, fb);
        for (size_t l = 0; l < lines.size(); l++)
          display_text(st.titleFont, lines[l].c_str(), x + 8, y + 4 + l * st.titleH + (st.titleH + capT) / 2 - 2,
                       GREY_BLACK, GREY_LIGHT);
      } else {
        char t[40];
        timeLabel(it, day, true, t, sizeof t);
        String tt = display_fit_text(st.timeFont, t, colW);
        display_text(st.timeFont, tt.c_str(), x + 2, y + font_cap_height(st.timeFont) + 4, GREY_DARK);
        for (size_t l = 0; l < lines.size(); l++)
          display_text(st.titleFont, lines[l].c_str(), x + 2,
                       y + st.timeH + l * st.titleH + (st.titleH + capT) / 2 - 4);
      }
      y += h + st.gap;
    }
  }
  // Column dividers last.
  for (int d = 1; d < numDays; d++) {
    int x = MARGIN + d * (colW + COL_GAP) - COL_GAP / 2;
    epd_draw_vline(x, EV_TOP, EV_BOTTOM - EV_TOP, GREY_LIGHT, fb);
  }
}

void display_render_cal_agenda(const std::vector<CalItem>& items, int64_t firstDay, int numDays,
                               int64_t today, size_t more, const char* footer,
                               const char* message, const char* messageDetail) {
  if (!display_fb()) return;
  display_begin_frame();
  uint8_t* fb = display_fb();

  int freeX = headerRight("Month", 150, TOUCH_CAL_MONTH);   // "Month" 116px measured
  {
    // Title: today's full date - the one thing the view can't show otherwise.
    int y, m, d, wd;
    dayParts(today, y, m, d, wd);
    char t[40];
    snprintf(t, sizeof t, "%s %d %s", WD_LONG[wd], d, MON_LONG[m - 1]);
    headerTitle(numDays <= 3 ? t : (numDays == 7 ? "Next 7 days" : "Coming up"), freeX);
  }
  epd_draw_hline(MARGIN, HDR_LINE_Y, EPD_WIDTH - 2 * MARGIN, GREY_BLACK, fb);

  if (message) {
    drawMessage(message, messageDetail);
    drawFooter(footer);
    display_end_frame();
    return;
  }

  if (numDays <= 3) {
    renderThreeDays(items, firstDay, numDays, today);
    drawFooter(footer);
    display_end_frame();
    return;
  }

  const int rowH = (BODY_BOTTOM - BODY_TOP) / numDays;   // 60px for 7 days
  std::vector<Seg> segs;
  std::vector<int> lineOf, xOf;

  for (int d = 0; d < numDays; d++) {
    int64_t day = firstDay + d;
    int y = BODY_TOP + d * rowH;
    int yy, mm, dd, wd;
    dayParts(day, yy, mm, dd, wd);

    // --- Day label: "Today" in white on black, other days plain ---
    bool isToday = day == today;
    char label[24];
    snprintf(label, sizeof label, "%s %d", isToday ? "Today" : WD_SHORT[wd], dd);
    int capM = font_cap_height(FONT_MEDIUM);
    int labelBase = y + (rowH + capM) / 2;
    if (isToday) {
      epd_fill_rect(MARGIN, y + 3, AG_LABEL_W, rowH - 6, GREY_BLACK, fb);
      display_text(FONT_MEDIUM, label, MARGIN + 12, labelBase, GREY_WHITE, GREY_BLACK);
    } else {
      bool weekend = (wd == 0 || wd == 6);
      display_text(FONT_MEDIUM, label, MARGIN + 12, labelBase, weekend ? GREY_DARK : GREY_BLACK);
    }

    // --- Events for the day ---
    std::vector<int> dayItems;
    for (size_t i = 0; i < items.size(); i++)
      if (onDay(items[i], day)) dayItems.push_back((int)i);

    if (dayItems.empty()) {
      display_text(FONT_MEDIUM, "-", AG_EVENTS_X, labelBase, GREY_MID);
    } else {
      // Try one line of the medium font; if the day doesn't fit, two lines
      // of the small font; if still not, as many as fit plus "+N more".
      // Titles may be shortened, but not below ~8 characters.
      const GFXfont* f = FONT_MEDIUM;
      int lines = 1;
      buildSegs(items, dayItems, day, f, segs);
      int fit = placeOnce(items, segs, f, 1, 130, 0, false, lineOf, xOf);
      if (fit < (int)segs.size()) {
        f = FONT_SMALL;
        lines = 2;
        buildSegs(items, dayItems, day, f, segs);
        fit = placeSegs(items, segs, f, 2, 85, lineOf, xOf);
      }
      int cap = font_cap_height(f);
      int lineH = lines == 1 ? rowH : rowH / 2;
      int lastLine = 0, lastX = 0;
      for (int i = 0; i < fit; i++) {
        const Seg& sg = segs[i];
        const CalItem& it = items[sg.item];
        int base = y + lineOf[i] * lineH + (lineH + cap) / 2 + (lines == 2 ? (lineOf[i] == 0 ? 2 : -2) : 0);
        int x = AG_EVENTS_X + xOf[i];
        if (it.allDay) {
          int chipTop = base - cap - (lines == 1 ? 8 : 5);
          int chipH = cap + (lines == 1 ? 18 : 12);
          epd_fill_rect(x, chipTop, sg.w, chipH, GREY_LIGHT, fb);
          display_text(f, sg.title.c_str(), x + 8, base, GREY_BLACK, GREY_LIGHT);
        } else {
          display_text(f, sg.time, x, base, GREY_DARK);
          display_text(f, sg.title.c_str(), x + sg.timeW + AG_TIME_GAP, base);
        }
        lastLine = lineOf[i];
        lastX = xOf[i] + sg.w;
      }
      size_t left = segs.size() - fit;
      if (left > 0) {
        char m[24];
        snprintf(m, sizeof m, "+%u more", (unsigned)left);
        int base = y + lastLine * lineH + (lineH + cap) / 2 + (lines == 2 ? (lastLine == 0 ? 2 : -2) : 0);
        display_text(f, m, AG_EVENTS_X + lastX + AG_SEG_GAP, base, GREY_DARK);
      }
    }
  }

  // Row dividers last (see the note at the top of the file).
  for (int d = 1; d < numDays; d++)
    epd_draw_hline(MARGIN, BODY_TOP + d * rowH, EPD_WIDTH - 2 * MARGIN, GREY_LIGHT, fb);

  // Events dropped by the query's cap (a very busy week): say so.
  if (more > 0) {
    char m[48];
    snprintf(m, sizeof m, "+%u more this week - see Month", (unsigned)more);
    String f = footer ? String(footer) + "   " + m : String(m);
    drawFooter(f.c_str());
  } else {
    drawFooter(footer);
  }
  display_end_frame();
}

// ---------------------------------------------------------------------------
// Month grid

static int64_t gridStartDay(int year, int month) {
  int64_t first = cal_days_from_civil(year, month, 1);
  int wd = cal_weekday(first);   // 0 = Sunday
#if CALENDAR_WEEK_STARTS_MONDAY
  int back = (wd + 6) % 7;
#else
  int back = wd;
#endif
  return first - back;
}

void cal_month_grid_range(int year, int month, int64_t& firstDay, int& weeks) {
  firstDay = gridStartDay(year, month);
  int64_t last = cal_days_from_civil(year, month, cal_days_in_month(year, month));
  weeks = (int)((last - firstDay) / 7 + 1);
}

void display_render_cal_month(int year, int month, const std::vector<CalItem>& items, int64_t today,
                              bool canPrev, bool canNext, const char* footer,
                              const char* message, const char* messageDetail) {
  if (!display_fb()) return;
  display_begin_frame();
  uint8_t* fb = display_fb();

  // Header: [<] Month Year [>] ........ [Today] [Agenda] [List]
  int freeX = headerRight("3 days", 170, TOUCH_CAL_AGENDA);
  int ty, tm, td, twd;
  dayParts(today, ty, tm, td, twd);
  bool showingThisMonth = (year == ty && month == tm);
  const int TODAY_W = 140;                                    // "Today" 114px measured
  int todayX = freeX - TODAY_W;
  if (!showingThisMonth) headerButton(todayX, TODAY_W, "Today", TOUCH_CAL_TODAY);
  const int ARROW_W = 64;
  arrowButton(MARGIN, ARROW_W, true, canPrev, TOUCH_CAL_PREV);
  int nextX = todayX - GAP - ARROW_W;
  arrowButton(nextX, ARROW_W, false, canNext, TOUCH_CAL_NEXT);
  char title[32];
  snprintf(title, sizeof title, "%s %d", MON_LONG[month - 1], year);
  {
    // Title centred between the arrows.
    int left = MARGIN + ARROW_W + 12, right = nextX - 12;
    const GFXfont* f = display_text_width(FONT_LARGE, title) <= right - left ? FONT_LARGE : FONT_MEDIUM;
    int w = display_text_width(f, title);
    display_text(f, title, left + (right - left - w) / 2, HDR_Y + (HDR_H + font_cap_height(f)) / 2);
  }
  epd_draw_hline(MARGIN, HDR_LINE_Y, EPD_WIDTH - 2 * MARGIN, GREY_BLACK, fb);

  if (message) {
    drawMessage(message, messageDetail);
    drawFooter(footer);
    display_end_frame();
    return;
  }

  // Weekday names
  const int LABEL_Y = 102, GRID_TOP = 110;
  const int GRID_W = EPD_WIDTH - 2 * MARGIN;
  auto colX = [&](int c) { return MARGIN + c * GRID_W / 7; };
  for (int c = 0; c < 7; c++) {
#if CALENDAR_WEEK_STARTS_MONDAY
    const char* name = WD_SHORT[(c + 1) % 7];
#else
    const char* name = WD_SHORT[c];
#endif
    display_text(FONT_SMALL, name, colX(c) + 6, LABEL_Y, GREY_DARK);
  }

  int64_t first;
  int weeks;
  cal_month_grid_range(year, month, first, weeks);
  int rowH = (BODY_BOTTOM - GRID_TOP) / weeks;
  // Five-week months (rows ~78px): the day number gets its own line and
  // events use the full cell width below it - two of them. Six-week months
  // (rows ~65px) only have room for one line under the number, so there the
  // number shares the first line with an event instead.
  const int LINE = 26;           // Roboto12 line pitch in a cell (letters are 24 up / 7 down)
  const int NUM_BASE = 21;       // day number baseline below the cell top (digits are 19 tall)
  const int DESC = 6;            // room needed below a baseline
  bool numberOwnLine = rowH >= NUM_BASE + 24 + LINE + DESC;
  int firstBase = numberOwnLine ? NUM_BASE + 24 : NUM_BASE;

  for (int r = 0; r < weeks; r++) {
    for (int c = 0; c < 7; c++) {
      int64_t day = first + r * 7 + c;
      int x = colX(c), w = colX(c + 1) - x;
      int y = GRID_TOP + r * rowH;
      int yy, mm, dd, wd;
      dayParts(day, yy, mm, dd, wd);
      bool inMonth = (mm == month);
      bool isToday = (day == today);

      // Day number, top right. Today: white on a black box.
      char num[4];
      snprintf(num, sizeof num, "%d", dd);
      int nw = display_text_width(FONT_SMALL, num);
      int nx = x + w - nw - 8;
      if (isToday) {
        epd_fill_rect(nx - 5, y + 3, nw + 10, 23, GREY_BLACK, fb);
        display_text(FONT_SMALL, num, nx, y + NUM_BASE, GREY_WHITE, GREY_BLACK);
      } else {
        display_text(FONT_SMALL, num, nx, y + NUM_BASE, inMonth ? GREY_BLACK : GREY_MID);
      }

      // Events: as many lines as the cell holds; the last becomes "+N" if needed.
      std::vector<int> dayItems;
      for (size_t i = 0; i < items.size(); i++)
        if (onDay(items[i], day)) dayItems.push_back((int)i);
      int maxLines = 0;
      while (firstBase + maxLines * LINE + DESC <= rowH) maxLines++;
      int shown = (int)dayItems.size() <= maxLines ? (int)dayItems.size() : maxLines - 1;
      for (int k = 0; k < shown; k++) {
        const CalItem& it = items[dayItems[k]];
        int base = y + firstBase + k * LINE;
        int tx = x + 5;
        bool sharesNumberRow = !numberOwnLine && k == 0;
        int room = w - 10 - (sharesNumberRow ? nw + 14 : 0);
        String t = display_fit_text(FONT_SMALL, it.title, room - (it.allDay ? 6 : 0));
        if (it.allDay) {
          // All-day events on a grey "chip", like Google's filled bars.
          epd_fill_rect(tx - 2, base - 20, room + 2, 25, GREY_LIGHT, fb);
          display_text(FONT_SMALL, t.c_str(), tx + 2, base, inMonth ? GREY_BLACK : GREY_DARK, GREY_LIGHT);
        } else {
          display_text(FONT_SMALL, t.c_str(), tx, base, inMonth ? GREY_BLACK : GREY_DARK);
        }
      }
      if ((int)dayItems.size() > shown) {
        char m[24];
        snprintf(m, sizeof m, "+%d more", (int)dayItems.size() - shown);
        int base = y + firstBase + shown * LINE;
        int room = w - 10 - (!numberOwnLine && shown == 0 ? nw + 14 : 0);
        String t = display_fit_text(FONT_SMALL, m, room);
        display_text(FONT_SMALL, t.c_str(), x + 5, base, GREY_DARK);
      }

      display_add_target(TOUCH_CAL_DAY, String((long)day), x, y, w, rowH);
    }
  }

  // Grid lines last.
  for (int r = 0; r <= weeks; r++) epd_draw_hline(MARGIN, GRID_TOP + r * rowH, GRID_W, GREY_MID, fb);
  for (int c = 0; c <= 7; c++) epd_draw_vline(colX(c), GRID_TOP, weeks * rowH, GREY_MID, fb);
  // Today: a heavier outline.
  if (today >= first && today < first + weeks * 7) {
    int r = (int)((today - first) / 7), c = (int)((today - first) % 7);
    int x = colX(c), w = colX(c + 1) - x, y = GRID_TOP + r * rowH;
    for (int k = 0; k < 2; k++) epd_draw_rect(x + k, y + k, w + 1 - 2 * k, rowH + 1 - 2 * k, GREY_BLACK, fb);
  }

  drawFooter(footer);
  display_end_frame();
}

// ---------------------------------------------------------------------------
// One day

void display_render_cal_day(int64_t day, const std::vector<CalItem>& items, int64_t today,
                            size_t more, const char* footer) {
  if (!display_fb()) return;
  display_begin_frame();
  uint8_t* fb = display_fb();

  int freeX = headerRight("Back", 130, TOUCH_CAL_BACK);   // "Back" 89px measured
  int y, m, d, wd;
  dayParts(day, y, m, d, wd);
  char title[48];
  const char* prefix = day == today ? "Today - " : day == today + 1 ? "Tomorrow - " : "";
  snprintf(title, sizeof title, "%s%s %d %s", prefix, WD_LONG[wd], d, MON_LONG[m - 1]);
  headerTitle(title, freeX);
  epd_draw_hline(MARGIN, HDR_LINE_Y, EPD_WIDTH - 2 * MARGIN, GREY_BLACK, fb);

  std::vector<int> mine;
  for (size_t i = 0; i < items.size(); i++)
    if (onDay(items[i], day)) mine.push_back((int)i);

  if (mine.empty()) {
    display_text(FONT_LARGE, "Nothing on this day.", MARGIN, BODY_TOP + 90, GREY_DARK);
  } else {
    const GFXfont* f = FONT_MEDIUM;
    const int LINE_H = 44, TIME_W = 300;   // "10:30am - 11:45pm" ~290px in Roboto 18
    int capH = font_cap_height(f);
    int maxLines = (BODY_BOTTOM - BODY_TOP) / LINE_H;
    size_t hidden = more;
    int shown = (int)mine.size();
    if (shown > maxLines) {
      hidden += shown - (maxLines - 1);
      shown = maxLines - 1;
    }
    for (int k = 0; k < shown; k++) {
      const CalItem& it = items[mine[k]];
      int base = BODY_TOP + k * LINE_H + capH + (LINE_H - capH) / 2;
      char t[40];
      timeLabel(it, day, true, t, sizeof t);
      if (it.allDay && it.end - it.start > MIN_PER_DAY) {
        int ey, em, ed, ewd;
        dayParts(cal_day_of(it.end) - 1, ey, em, ed, ewd);
        snprintf(t, sizeof t, "All day, to %s %d", WD_SHORT[ewd], ed);
      }
      display_text(f, t, MARGIN + 8, base, it.allDay ? GREY_DARK : GREY_BLACK);
      String title = display_fit_text(f, it.title, EPD_WIDTH - 2 * MARGIN - TIME_W - 16);
      display_text(f, title.c_str(), MARGIN + 8 + TIME_W, base);
      if (k + 1 < shown)
        epd_draw_hline(MARGIN, BODY_TOP + (k + 1) * LINE_H - 2, EPD_WIDTH - 2 * MARGIN, GREY_LIGHT, fb);
    }
    if (hidden > 0) {
      char buf[40];
      snprintf(buf, sizeof buf, "+%u more", (unsigned)hidden);
      display_text(f, buf, MARGIN + 8, BODY_TOP + shown * LINE_H + capH + (LINE_H - capH) / 2, GREY_DARK);
    }
  }

  drawFooter(footer);
  display_end_frame();
}
