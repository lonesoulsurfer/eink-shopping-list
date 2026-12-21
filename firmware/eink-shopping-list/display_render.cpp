#include "display_render.h"
#include "display_internal.h"
#include "qr_render.h"
#include "epd_driver.h"
#include "device_settings.h"
#include "panel_lock.h"
// Fonts ship in the LilyGo-EPD47 library's src folder (esp32s3 branch) -
// no copies needed in the sketch folder. Included HERE ONLY (see
// display_internal.h); other display code uses the FONT_* pointers.
#include "firasans.h"   // main text
#include "roboto12.h"   // smaller section labels
#include "roboto18.h"   // calendar text

const GFXfont* const FONT_LARGE = &FiraSans;
const GFXfont* const FONT_MEDIUM = &Roboto18;
const GFXfont* const FONT_SMALL = &Roboto12;

static uint8_t* framebuffer = nullptr;
static std::vector<TouchTarget> g_touch_targets;

// LILYGO's own docs warn this panel ghosts / can take permanent damage
// under heavy partial refresh. We do a full clear+redraw every call, and
// the caller (main.ino) debounces rapid-fire edits so we're not hammering
// the panel on every keystroke or tap.
static const int MARGIN_X = 24;
static const int LINE_HEIGHT = 40;
static const int TITLE_Y = 60;
static const int CHECKBOX_SIZE = 26;
// QR screen: 33 modules * 10px = 330px (~36mm on this panel). The old
// 3px overlay was ~10mm across - too small for many phone cameras.
static const int QR_SCREEN_MODULE_SIZE = 10;
static const int JOIN_TOUCH_PAD = 10;   // extra touch slop around the header buttons
// Header buttons. 48px tall so FiraSans labels (caps 29px, "J" dips 7px
// below the baseline) sit inside the box - the old 34px box had the
// labels poking out of the top.
static const int JOIN_BTN_W = 90;       // "Join" measures 70px in FiraSans
static const int JOIN_BTN_H = 48;
static const int HEADER_BTN_Y = 18;   // vertically centred on the title
static const int SEND_BTN_W = 112;      // "Send" 91px
static const int CAL_BTN_W = 190;       // "Calendar" 167px
static const int BTN_GAP = 16;
static const int STOCK_BTN_W = 112;  // "ANT" ~70px in FiraSans; longer tickers are fitted
// Narrowest gap the status line gets beside the title; less than this and
// it replaces the title instead (see display_render).
static const int STATUS_MIN_W = 190;
static const int NUM_COLS = 3;

// "Also need" rows use the smaller Roboto12 (same size as the section
// labels), so twice as many fit: 18 visible with 12 everyday items, vs 9
// in FiraSans. Change ADHOC_FONT to &FiraSans (and ADHOC_LINE_HEIGHT to
// 40, ADHOC_ASCENDER to 39) for bigger text and ~12 visible items.
#define ADHOC_FONT ((GFXfont*)&Roboto12)
static const int ADHOC_LINE_HEIGHT = 30;  // Roboto12 advance_y is 29
static const int ADHOC_ASCENDER = 24;     // Roboto12 ascender
static const int ADHOC_DESCENDER = 7;     // Roboto12 descender (magnitude)

// 912px usable width / 3 columns = 304px each. Long item/added-by names
// (roughly >18 chars at this font size) may run close to or past the next
// column - not measured precisely here since exact glyph widths depend on
// the FiraSans metrics baked into the library. Worth eyeballing once it's
// on real hardware with your actual household's item names.
// --- Text measuring -------------------------------------------------------
// All widths come from the library's own get_text_bounds, so layout checks
// match what's drawn. Fixed strings on each screen were also measured
// against the real font tables at design time; anything a user types
// (item names, "added by" names) is fitted at runtime with fitText().
static int textWidth(const GFXfont* font, const char* s) {
  int32_t x = 0, y = 0, x1, y1, w, h;
  get_text_bounds(font, s, &x, &y, &x1, &y1, &w, &h, NULL);
  return w;
}

// Returns text unchanged if it fits in maxW pixels, otherwise shortened
// with "..." so it never runs into the next column or off the panel.
static String fitText(const GFXfont* font, const String& text, int maxW) {
  if (textWidth(font, text.c_str()) <= maxW) return text;
  String t = text;
  while (t.length() > 0) {
    t.remove(t.length() - 1);
    // don't leave half of a multi-byte UTF-8 character behind
    while (t.length() > 0 && ((uint8_t)t[t.length() - 1] & 0xC0) == 0x80) t.remove(t.length() - 1);
    String candidate = t;
    candidate.trim();
    candidate += "...";
    if (textWidth(font, candidate.c_str()) <= maxW) return candidate;
  }
  return "...";
}

// Draws a label horizontally centred in a button box.
static void drawButtonLabel(int boxX, int boxW, int baselineY, const char* label) {
  int32_t lx = boxX + (boxW - textWidth((GFXfont*)&FiraSans, label)) / 2;
  int32_t ly = baselineY;
  writeln((GFXfont*)&FiraSans, label, &lx, &ly, framebuffer);
}

// --- Shared helpers (display_internal.h) ----------------------------------


uint8_t* display_fb() { return framebuffer; }

int font_cap_height(const GFXfont* font) {
  if (font == FONT_LARGE) return 29;    // measured: "H" in each font
  if (font == FONT_MEDIUM) return 26;
  return 19;
}

// Every screen goes through these two, so every refresh holds the panel
// lock (see panel_lock.h) from the first touch of the panel to the last.
static bool frameHoldsLock = false;

// --- Quiet (no-flash) updates ---
// A normal frame runs epd_clear(): the whole panel flashes black/white a few
// times, which wipes any ghosting. For the stock screen's timed updates that
// flash every 5 minutes is distracting, so those frames instead:
//   1. compare the new frame with what the panel shows now (shownFrame),
//   2. "draw with white ink" just the old pixels that changed (erases them),
//   3. draw just the new pixels that changed.
// Unchanged pixels get no drive at all (white = 15 = no-op in both modes),
// so the header, buttons and most of the chart don't move. One erase pass
// leaves a faint ghost, so every QUIET_FULL_EVERY-th timed update is a normal
// full refresh again (about every 30 minutes at the 5-minute rate).
static const int QUIET_FULL_EVERY = 6;
static const size_t FRAME_BYTES = EPD_WIDTH * EPD_HEIGHT / 2;
static uint8_t* shownFrame = nullptr;  // panel contents, panel orientation
static uint8_t* eraseBuf = nullptr;    // scratch: old changed pixels
static bool shownValid = false;        // shownFrame matches the panel
static bool frameQuiet = false;        // this frame is a quiet one
static int quietSinceFull = 0;

static void rotateFrame();

void display_begin_frame(bool quiet) {
  // 30 s is far longer than any download; if it ever runs out, draw anyway
  // rather than leave the screen stale, and say so.
  frameHoldsLock = panel_lock_take(30000);
  if (!frameHoldsLock) Serial.println("display: panel lock timed out - drawing anyway");
  g_touch_targets.clear();
  frameQuiet = quiet && shownValid && shownFrame && eraseBuf &&
               quietSinceFull < QUIET_FULL_EVERY - 1;
  epd_poweron();
  if (!frameQuiet) epd_clear();
  memset(framebuffer, 0xFF, FRAME_BYTES);
}

// Steps 1-3 above. framebuffer is already in panel orientation.
static void quietPush() {
  const int rowBytes = EPD_WIDTH / 2;
  int y0 = -1, y1 = -1;
  for (int y = 0; y < EPD_HEIGHT; y++) {
    if (memcmp(framebuffer + y * rowBytes, shownFrame + y * rowBytes, rowBytes) != 0) {
      if (y0 < 0) y0 = y;
      y1 = y;
    }
  }
  if (y0 < 0) return;  // nothing changed - nothing to drive
  // Diff buffers: changed pixels keep their value, the rest go white (15),
  // which neither mode drives. shownFrame's old contents aren't needed once
  // read, so it holds the "new pixels" half (end_frame refills it after).
  for (size_t i = (size_t)y0 * rowBytes; i < (size_t)(y1 + 1) * rowBytes; i++) {
    uint8_t o = shownFrame[i], n = framebuffer[i];
    uint8_t er = 0xFF, dr = 0xFF;
    if ((o ^ n) & 0x0F) { er = (er & 0xF0) | (o & 0x0F); dr = (dr & 0xF0) | (n & 0x0F); }
    if ((o ^ n) & 0xF0) { er = (er & 0x0F) | (o & 0xF0); dr = (dr & 0x0F) | (n & 0xF0); }
    eraseBuf[i] = er;
    shownFrame[i] = dr;
  }
  Rect_t area = {.x = 0, .y = y0, .width = EPD_WIDTH, .height = y1 - y0 + 1};
  epd_draw_image(area, eraseBuf + (size_t)y0 * rowBytes, WHITE_ON_WHITE);
  epd_draw_image(area, shownFrame + (size_t)y0 * rowBytes, BLACK_ON_WHITE);
}

void display_end_frame() {
  rotateFrame();
  if (frameQuiet) {
    quietPush();
    quietSinceFull++;
  } else {
    epd_draw_grayscale_image(epd_full_screen(), framebuffer);
    quietSinceFull = 0;
  }
  if (shownFrame) {
    memcpy(shownFrame, framebuffer, FRAME_BYTES);
    shownValid = true;
  }
  frameQuiet = false;
  epd_poweroff();
  if (frameHoldsLock) panel_lock_give();
  frameHoldsLock = false;
}

void display_add_target(TouchTargetType type, const String& id, int x, int y, int w, int h) {
  TouchTarget t;
  t.type = type;
  t.id = id;
  t.x = x; t.y = y; t.w = w; t.h = h;
  g_touch_targets.push_back(t);
}

int display_text_width(const GFXfont* font, const char* s) { return textWidth(font, s); }

String display_fit_text(const GFXfont* font, const String& text, int maxW) {
  return fitText(font, text, maxW);
}

void display_text(const GFXfont* font, const char* s, int x, int y, uint8_t fg, uint8_t bg) {
  if (!s || !s[0]) return;
  FontProperties props = {};
  props.fg_color = fg >> 4;
  props.bg_color = bg >> 4;
  int32_t cx = x, cy = y;
  write_mode((GFXfont*)font, s, &cx, &cy, framebuffer, BLACK_ON_WHITE, &props);
}

void display_button(int x, int y, int w, int h, const char* label, const GFXfont* font, bool filled) {
  if (filled) {
    epd_fill_rect(x, y, w, h, GREY_BLACK, framebuffer);
  } else {
    epd_draw_rect(x, y, w, h, GREY_BLACK, framebuffer);
    epd_draw_rect(x + 1, y + 1, w - 2, h - 2, GREY_BLACK, framebuffer);   // 2px border
  }
  int lx = x + (w - textWidth(font, label)) / 2;
  int ly = y + (h + font_cap_height(font)) / 2;
  display_text(font, label, lx, ly, filled ? GREY_WHITE : GREY_BLACK, filled ? GREY_BLACK : GREY_WHITE);
}

static int columnWidth() {
  return (EPD_WIDTH - 2 * MARGIN_X) / NUM_COLS;
}

static int columnX(int col) {
  return MARGIN_X + col * columnWidth();
}

// Sends the finished framebuffer to the panel, rotated 180 degrees first if
// SCREEN_ROTATE_180 is set. Everything is drawn in normal coordinates and
// flipped only here, so no layout code needs to know about rotation.
// Each byte holds two 4-bit pixels, so a 180-degree turn is: reverse the
// byte order, then swap the two pixels within each byte. The framebuffer
// is cleared at the start of every draw, so flipping it in place is safe.
static void rotateFrame() {
#if SCREEN_ROTATE_180
  const size_t n = EPD_WIDTH * EPD_HEIGHT / 2;
  for (size_t i = 0, j = n - 1; i < j; i++, j--) {
    uint8_t a = framebuffer[i], b = framebuffer[j];
    framebuffer[i] = (uint8_t)((b << 4) | (b >> 4));
    framebuffer[j] = (uint8_t)((a << 4) | (a >> 4));
  }
  // n is even, so there's no middle byte left unswapped.
#endif
}

void display_init() {
  panel_lock_init();
  epd_init();
  framebuffer = (uint8_t*)ps_calloc(sizeof(uint8_t), EPD_WIDTH * EPD_HEIGHT / 2);
  memset(framebuffer, 0xFF, EPD_WIDTH * EPD_HEIGHT / 2);
  // For quiet updates (PSRAM, 2 x 253 KB). If either fails, every frame is
  // simply a normal full refresh.
  shownFrame = (uint8_t*)ps_malloc(FRAME_BYTES);
  eraseBuf = (uint8_t*)ps_malloc(FRAME_BYTES);
}

void display_render_setup_screen() {
  if (!framebuffer) return;
  display_begin_frame();

  int32_t cursor_x = MARGIN_X;
  int32_t cursor_y = TITLE_Y;
  writeln((GFXfont*)&FiraSans, "House Helper - setup needed", &cursor_x, &cursor_y, framebuffer);
  epd_draw_hline(MARGIN_X, TITLE_Y + 14, EPD_WIDTH - 2 * MARGIN_X, 0x00, framebuffer);

  int contentY = TITLE_Y + 14 + 36;

  // --- Right column: scan-to-join WiFi QR code ---
  // Standard "WiFi QR" format most phone cameras recognize natively -
  // scanning it joins the "HouseHelper-Setup" network directly, no
  // manual searching or typing. T:nopass because the setup hotspot is
  // deliberately open (no password) so it's reachable without friction;
  // if you ever add a password to it, this string needs P:<password>
  // added too, and a longer QR version to fit it.
  // No text label above the code: there's no room for one in this column,
  // and step 1 of the instructions already says "Scan the QR code".
  // 5px modules = 165px (~18mm), big enough for phone cameras, and still
  // clear of the instruction text, which ends around x=740.
  int qrModuleSize = 5;
  int qrPixels = QR_MODULES * qrModuleSize;
  int qrX = EPD_WIDTH - MARGIN_X - qrPixels;
  int qrY = contentY - 24;  // top-align with the first instruction line
  draw_qr_code(framebuffer, "WIFI:T:nopass;S:" SETUP_HOTSPOT_NAME ";;", qrX, qrY, qrModuleSize);

  // --- Left column: step-by-step instructions, for anyone whose camera
  //     doesn't support WiFi QR codes or who'd rather just read steps ---
  const char* lines[] = {
    "1. Scan the QR code, or manually join:",
    "   " SETUP_HOTSPOT_NAME,
    "",
    "2. A setup page opens automatically",
    "   (or browse to 192.168.4.1)",
    "",
    "3. Enter your WiFi, plus optional",
    "   calendar link, email and alerts",
  };
  int y = contentY;
  for (const char* line : lines) {
    cursor_x = MARGIN_X;
    cursor_y = y;
    writeln((GFXfont*)&FiraSans, line, &cursor_x, &cursor_y, framebuffer);
    y += LINE_HEIGHT;
  }

  display_end_frame();
}

static void drawCheckboxRow(int x, int y, bool checked, const String& label) {
  epd_draw_rect(x, y, CHECKBOX_SIZE, CHECKBOX_SIZE, 0x00, framebuffer);
  if (checked) {
    epd_fill_rect(x + 5, y + 5, CHECKBOX_SIZE - 10, CHECKBOX_SIZE - 10, 0x00, framebuffer);
  }
  int32_t cursor_x = x + CHECKBOX_SIZE + 14;
  int32_t cursor_y = y + CHECKBOX_SIZE - 6;
  // Room for the name: the rest of the column, minus a small gutter.
  int maxW = columnWidth() - 8 - (CHECKBOX_SIZE + 14);
  String fitted = fitText((GFXfont*)&FiraSans, label, maxW);
  writeln((GFXfont*)&FiraSans, fitted.c_str(), &cursor_x, &cursor_y, framebuffer);
}

void display_render_qr_screen(const String& joinUrl, int timeoutSec) {
  if (!framebuffer) return;
  display_begin_frame();

  int32_t cursor_x = MARGIN_X;
  int32_t cursor_y = TITLE_Y;
  writeln((GFXfont*)&FiraSans, "Open the list on your phone", &cursor_x, &cursor_y, framebuffer);
  epd_draw_hline(MARGIN_X, TITLE_Y + 14, EPD_WIDTH - 2 * MARGIN_X, 0x00, framebuffer);

  int qrPixels = QR_MODULES * QR_SCREEN_MODULE_SIZE;
  int qrX = MARGIN_X + 16;   // left edge; background is white, so the
  int qrY = TITLE_Y + 40;    // quiet zone around the code is automatic
  draw_qr_code(framebuffer, joinUrl.c_str(), qrX, qrY, QR_SCREEN_MODULE_SIZE);

  // The address in readable form, for phones that won't scan the code:
  // "http://192.168.0.162/" -> "192.168.0.162". Longest possible line,
  // "Or type: 192.168.100.200", measures 443px of the 526px available.
  String shortUrl = joinUrl;
  shortUrl.replace("http://", "");
  if (shortUrl.endsWith("/")) shortUrl.remove(shortUrl.length() - 1);
  String typeLine = "Or type: " + shortUrl;

  char timeoutLine[48];
  snprintf(timeoutLine, sizeof(timeoutLine), "Closes by itself in %d s", timeoutSec);
  const char* lines[] = {
    "1. Phone on home WiFi",         // measured widths, FiraSans:
    "2. Point camera at the code",   // widest line 512px, room 526px
    "3. Tap the link that pops up",
    typeLine.c_str(),
    "Tap anywhere to close",
    timeoutLine,
  };
  int textX = qrX + qrPixels + 40;
  int y = qrY + 40;
  for (const char* line : lines) {
    cursor_x = textX;
    cursor_y = y;
    writeln((GFXfont*)&FiraSans, line, &cursor_x, &cursor_y, framebuffer);
    y += LINE_HEIGHT;
  }

  TouchTarget closeTarget;
  closeTarget.type = TOUCH_CLOSE_QR;
  closeTarget.x = 0;
  closeTarget.y = 0;
  closeTarget.w = EPD_WIDTH;
  closeTarget.h = EPD_HEIGHT;
  g_touch_targets.push_back(closeTarget);

  display_end_frame();
}

void display_render(const std::vector<FavoriteItem>& favorites,
                     const std::vector<ListItem>& items,
                     bool showSendButton,
                     const char* statusText,
                     const char* stockButtonLabel) {
  if (!framebuffer) return;
  display_begin_frame();

  // --- Join button, top-right - opens the dedicated QR screen ---
  int btnX = EPD_WIDTH - MARGIN_X - JOIN_BTN_W;
  int btnY = HEADER_BTN_Y;
  display_button(btnX, btnY, JOIN_BTN_W, JOIN_BTN_H, "Join", FONT_LARGE);

  TouchTarget joinBtn;
  joinBtn.type = TOUCH_JOIN_BUTTON;
  joinBtn.x = btnX - JOIN_TOUCH_PAD;
  joinBtn.y = btnY - JOIN_TOUCH_PAD;
  joinBtn.w = JOIN_BTN_W + 2 * JOIN_TOUCH_PAD;
  joinBtn.h = JOIN_BTN_H + 2 * JOIN_TOUCH_PAD;
  g_touch_targets.push_back(joinBtn);

  // --- Send button, left of Join - emails the list (only if configured) ---
  int sendX = btnX - BTN_GAP - SEND_BTN_W;
  if (showSendButton) {
    display_button(sendX, btnY, SEND_BTN_W, JOIN_BTN_H, "Send", FONT_LARGE);

    // Padded like Join, except its right edge stops exactly where Join's
    // padded area starts, so the two can never both claim a tap.
    TouchTarget sendBtn;
    sendBtn.type = TOUCH_SEND_BUTTON;
    sendBtn.x = sendX - JOIN_TOUCH_PAD;
    sendBtn.y = btnY - JOIN_TOUCH_PAD;
    sendBtn.w = (btnX - JOIN_TOUCH_PAD) - sendBtn.x;
    sendBtn.h = JOIN_BTN_H + 2 * JOIN_TOUCH_PAD;
    g_touch_targets.push_back(sendBtn);
  }

  // --- Calendar button, left of Send (or of Join when Send is hidden) ---
  // Always shown: when no calendar is set up yet, the calendar screen says
  // how to add one, which is how people discover the feature.
  int nextBtnX = showSendButton ? sendX : btnX;
  int calX = nextBtnX - BTN_GAP - CAL_BTN_W;
  display_button(calX, btnY, CAL_BTN_W, JOIN_BTN_H, "Calendar", FONT_LARGE);
  // Padded like Send: its right edge stops where the next button's padded
  // area starts, so two buttons can never both claim a tap.
  display_add_target(TOUCH_OPEN_CALENDAR, "", calX - JOIN_TOUCH_PAD, btnY - JOIN_TOUCH_PAD,
                     (nextBtnX - JOIN_TOUCH_PAD) - (calX - JOIN_TOUCH_PAD),
                     JOIN_BTN_H + 2 * JOIN_TOUCH_PAD);
  int leftmostBtnX = calX;

  // --- Stock button, left of Calendar - opens the stock screen. Only
  // there once a Twelve Data API key is saved. ---
  if (stockButtonLabel && stockButtonLabel[0]) {
    int stockX = leftmostBtnX - BTN_GAP - STOCK_BTN_W;
    String label = display_fit_text(FONT_LARGE, String(stockButtonLabel), STOCK_BTN_W - 12);
    display_button(stockX, btnY, STOCK_BTN_W, JOIN_BTN_H, label.c_str(), FONT_LARGE);
    display_add_target(TOUCH_STOCK_BUTTON, "", stockX - JOIN_TOUCH_PAD, btnY - JOIN_TOUCH_PAD,
                       (leftmostBtnX - JOIN_TOUCH_PAD) - (stockX - JOIN_TOUCH_PAD),
                       JOIN_BTN_H + 2 * JOIN_TOUCH_PAD);
    leftmostBtnX = stockX;
  }

  // --- Title, plus the status line ("Sent to Sam", "No WiFi") ---
  // Normally the status sits between the title and the buttons. With all
  // four buttons up there's only ~70px left there, so the status takes the
  // title's place until it clears - the title is the one thing everyone
  // already knows.
  const int besideX = MARGIN_X + 272;  // clear of "Shopping List" (256px measured)
  const int rightEdge = leftmostBtnX - BTN_GAP;
  bool hasStatus = statusText && statusText[0];
  if (hasStatus && rightEdge - besideX < STATUS_MIN_W) {
    String fitted = display_fit_text(FONT_LARGE, String(statusText), rightEdge - MARGIN_X);
    display_text(FONT_LARGE, fitted.c_str(), MARGIN_X, TITLE_Y);
  } else {
    display_text(FONT_LARGE, "Shopping List", MARGIN_X, TITLE_Y);
    if (hasStatus) {
      // Medium font: a short name like "Sent to Sam" needs ~205px in FiraSans, ~185px in Roboto 18.
      String fitted = display_fit_text(FONT_MEDIUM, String(statusText), rightEdge - besideX);
      display_text(FONT_MEDIUM, fitted.c_str(), besideX, TITLE_Y - 2);
    }
  }

  epd_draw_hline(MARGIN_X, TITLE_Y + 14, EPD_WIDTH - 2 * MARGIN_X, 0x00, framebuffer);
  int y = TITLE_Y + 14 + 30;

  // --- Everyday items: tap the box when you notice you're out ---
  int32_t cursor_x = MARGIN_X;
  int32_t cursor_y = y;
  writeln((GFXfont*)&Roboto12, "Everyday items - tap when needed", &cursor_x, &cursor_y, framebuffer);
  // Next row's text top (checkbox row: baseline = rowY + 20, FiraSans
  // ascender 39) must clear this label's descender (7) with a few px spare.
  y += 30;

  int favRowsPerColumn = (favorites.size() + NUM_COLS - 1) / NUM_COLS;  // ceil
  int favStartY = y;

  for (size_t i = 0; i < favorites.size(); i++) {
    int col = i / favRowsPerColumn;
    int row = i % favRowsPerColumn;
    int rowX = columnX(col);
    int rowY = favStartY + row * LINE_HEIGHT;
    if (rowY > EPD_HEIGHT - LINE_HEIGHT) continue;  // ran out of room

    // Whole cell is tappable (checkbox + label), not just the 26px box -
    // that box plus 10px pad was only ~5mm square on this panel, which is
    // why favorites felt dead while the much bigger Join button didn't.
    // Cells tile exactly (LINE_HEIGHT tall, column width wide) so
    // neighbouring rows can never both claim the same tap.
    TouchTarget t;
    t.id = favorites[i].id;
    t.type = TOUCH_FAVORITE;
    t.x = rowX;
    t.y = rowY - (LINE_HEIGHT - CHECKBOX_SIZE) / 2;
    t.w = columnWidth() - 8;
    t.h = LINE_HEIGHT;
    g_touch_targets.push_back(t);

    drawCheckboxRow(rowX, rowY, favorites[i].needed, favorites[i].text);
  }

  y = favStartY + favRowsPerColumn * LINE_HEIGHT;

  y += 16;
  epd_draw_hline(MARGIN_X, y, EPD_WIDTH - 2 * MARGIN_X, 0x00, framebuffer);
  y += 30;

  // --- Ad-hoc list from the web app, also 3 columns ---
  cursor_x = MARGIN_X;
  cursor_y = y;
  writeln((GFXfont*)&Roboto12, "Also need", &cursor_x, &cursor_y, framebuffer);
  // Rows below are drawn at their text baseline: row ascender + this
  // label's descender (7) + a few px spare.
  y += ADHOC_ASCENDER + 7 + 5;

  if (items.empty()) {
    cursor_x = MARGIN_X;
    cursor_y = y;
    writeln(ADHOC_FONT, "Nothing extra right now.", &cursor_x, &cursor_y, framebuffer);
  } else {
    // Rows that fit per column: the last row's baseline plus its descender
    // must stay on the panel.
    int maxRows = (EPD_HEIGHT - ADHOC_DESCENDER - y) / ADHOC_LINE_HEIGHT + 1;
    if (maxRows < 1) maxRows = 1;  // guard: favorites section could in
                                    // theory push y this close to the
                                    // bottom; without this, i / maxRows
                                    // below would divide by zero
    int adHocStartY = y;
    // If there are more items than slots, the last slot says "+N more"
    // instead of silently dropping them - otherwise someone adding item 10
    // from a phone sees nothing change on the board and thinks it failed.
    size_t slots = (size_t)maxRows * NUM_COLS;
    bool overflow = items.size() > slots;
    size_t shown = overflow ? slots - 1 : items.size();
    if (overflow) {
      int col = shown / maxRows;
      int row = shown % maxRows;
      char more[32];
      snprintf(more, sizeof(more), "+%u more on phone", (unsigned)(items.size() - shown));
      int32_t mx = columnX(col);
      int32_t my = adHocStartY + row * ADHOC_LINE_HEIGHT;
      writeln((GFXfont*)&Roboto12, more, &mx, &my, framebuffer);
    }
    for (size_t i = 0; i < shown; i++) {
      int col = i / maxRows;
      int row = i % maxRows;

      int rowX = columnX(col);
      int rowY = adHocStartY + row * ADHOC_LINE_HEIGHT;

      // Item, then "(who added it)" after it on the same baseline, both in
      // ADHOC_FONT (Roboto12 - the same size as the "Also need" label).
      // The item always gets priority - it's what you're shopping for. The
      // name uses whatever room is left (up to NAME_MAX_W) and is left off
      // entirely if less than NAME_MIN_W remains.
      const int NAME_GAP = 8;
      const int NAME_MIN_W = 50;   // below this a name is just "(S...)"
      const int NAME_MAX_W = 110;  // "(Sarah)" = 81px, "(Christopher)" = 147px
      int room = columnWidth() - 8;
      String line = (items[i].done ? "[x] " : "[ ] ") + items[i].text;
      line = fitText(ADHOC_FONT, line, room);
      int itemW = textWidth(ADHOC_FONT, line.c_str());

      String name;
      int nameRoom = room - itemW - NAME_GAP;
      if (items[i].addedBy.length() > 0 && nameRoom >= NAME_MIN_W) {
        name = fitText((GFXfont*)&Roboto12, "(" + items[i].addedBy + ")",
                       min(nameRoom, NAME_MAX_W));
      }

      int32_t lx = rowX;
      int32_t ly = rowY;
      writeln(ADHOC_FONT, line.c_str(), &lx, &ly, framebuffer);
      if (name.length() > 0) {
        // Placed by measurement rather than relying on writeln's cursor.
        int32_t nx = rowX + itemW + NAME_GAP;
        int32_t ny = rowY;
        writeln((GFXfont*)&Roboto12, name.c_str(), &nx, &ny, framebuffer);
      }
    }
  }

  display_end_frame();
}

void display_render_send_picker(const std::vector<String>& names, int timeoutSec) {
  if (!framebuffer) return;
  display_begin_frame();

  int32_t cx = MARGIN_X;
  int32_t cy = TITLE_Y;
  writeln((GFXfont*)&FiraSans, "Send the list to:", &cx, &cy, framebuffer);
  epd_draw_hline(MARGIN_X, TITLE_Y + 14, EPD_WIDTH - 2 * MARGIN_X, 0x00, framebuffer);

  // Big, well-separated buttons: this screen is used standing at the
  // fridge, often by kids, so targets are generous (520x80px, ~57x9mm).
  const int BTN_W = 520, BTN_H = 80, BTN_SPACING = 100, FIRST_Y = 100;
  const int bx = (EPD_WIDTH - BTN_W) / 2;
  for (size_t i = 0; i < names.size() && i < 3; i++) {
    int by = FIRST_Y + i * BTN_SPACING;
    epd_draw_rect(bx, by, BTN_W, BTN_H, 0x00, framebuffer);
    epd_draw_rect(bx + 1, by + 1, BTN_W - 2, BTN_H - 2, 0x00, framebuffer);  // 2px border
    String label = fitText((GFXfont*)&FiraSans, names[i], BTN_W - 40);
    drawButtonLabel(bx, BTN_W, by + 55, label.c_str());

    TouchTarget t;
    t.id = String((int)i);
    t.type = TOUCH_PICK_RECIPIENT;
    t.x = bx; t.y = by; t.w = BTN_W; t.h = BTN_H;
    g_touch_targets.push_back(t);
  }

  // Cancel sits below the name buttons, smaller, so it's not hit by accident.
  const int CAN_W = 240, CAN_H = 60, CAN_Y = 420;
  const int canX = (EPD_WIDTH - CAN_W) / 2;
  epd_draw_rect(canX, CAN_Y, CAN_W, CAN_H, 0x00, framebuffer);
  drawButtonLabel(canX, CAN_W, CAN_Y + 45, "Cancel");
  TouchTarget cancel;
  cancel.type = TOUCH_CANCEL_PICKER;
  cancel.x = canX; cancel.y = CAN_Y; cancel.w = CAN_W; cancel.h = CAN_H;
  g_touch_targets.push_back(cancel);

  char footer[40];
  snprintf(footer, sizeof(footer), "Closes by itself in %d s", timeoutSec);
  int32_t fx = (EPD_WIDTH - textWidth((GFXfont*)&Roboto12, footer)) / 2;
  int32_t fy = 520;
  writeln((GFXfont*)&Roboto12, footer, &fx, &fy, framebuffer);

  display_end_frame();
}

// ===========================================================================
// Stock screen
// ===========================================================================
//
// Layout (960 x 540), baselines in brackets:
//   [60]  ANT  Anthropic PBC                                     [ List ]
//   ---------------------------------------------------------------------
//   [118] US$123.45   +1.23 (+1.01%)                     Market closed (18 Dec)
//                                                       Updated 6:12pm
//   [156] Open 120.10   High 125.00   Low 118.20   Vol 12.3M   IPO $83: +48.7%
//   [184] 100 shares: A$16,350.00  |  P&L +A$2,100.00 (+14.7%)  |  Today +A$405.00
//   chart, price scale on the right
//   [470] time labels
//   [515] Pinch or tap to zoom   US$1 = A$1.5300   [1D] [5D] [1M] [Max]
//
// Greys: the panel has 16 levels; colour bytes use the top 4 bits.
static const uint8_t GREY_FILL = 0xE0;   // area under the price line
static const uint8_t GREY_GRID = 0xB0;   // horizontal grid lines
static const uint8_t GREY_REF = 0x60;    // dashed reference lines
static const uint8_t GREY_BTN = 0xC0;    // selected range button

static const int CHART_RIGHT_LABEL_W = 78;  // price scale, right of the chart
static const int CHART_BOTTOM = 444;
static const int XLABEL_Y = 470;
// FiraSans capitals are ~33px tall, so the box is 52px with the baseline
// 44px down - the label sits inside with a few px to spare top and bottom.
static const int RANGE_BTN_W = 96;
static const int RANGE_BTN_H = 52;
static const int RANGE_BTN_GAP = 12;
static const int RANGE_BTN_Y = 482;
static const int RANGE_BTN_BASELINE = 44;

static const char* MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// 1234567.891 -> "1,234,567.89"
static String withCommas(double v, int decimals) {
  char buf[32];
  snprintf(buf, sizeof(buf), "%.*f", decimals, fabs(v));
  String s(buf);
  int dot = s.indexOf('.');
  int intEnd = dot >= 0 ? dot : s.length();
  String out;
  for (int i = 0; i < intEnd; i++) {
    out += s[i];
    int left = intEnd - 1 - i;
    if (left > 0 && left % 3 == 0) out += ',';
  }
  if (dot >= 0) out += s.substring(dot);
  return out;
}

// "$1,234.56", or with showPlus "+$1,234.56"; negatives always "-$...".
// sym replaces the "$" (e.g. "A$", "US$").
static String money(double v, bool showPlus = false, const char* sym = "$") {
  String sign = v < 0 ? "-" : (showPlus ? "+" : "");
  return sign + sym + withCommas(v, 2);
}

static String pct(double p) {
  char buf[16];
  snprintf(buf, sizeof(buf), "%+.2f%%", p);
  return String(buf);
}

static String volume(double v) {
  char buf[16];
  if (v >= 1e9) snprintf(buf, sizeof(buf), "%.2fB", v / 1e9);
  else if (v >= 1e6) snprintf(buf, sizeof(buf), "%.1fM", v / 1e6);
  else if (v >= 1e3) snprintf(buf, sizeof(buf), "%.0fK", v / 1e3);
  else snprintf(buf, sizeof(buf), "%.0f", v);
  return String(buf);
}

// "2026-12-18..." -> "18 Dec" (or "Dec '26" with monthYear)
static String shortDate(const char* dt, bool monthYear = false) {
  if (strlen(dt) < 10) return String(dt);
  int y = atoi(dt), m = atoi(dt + 5), d = atoi(dt + 8);
  if (m < 1 || m > 12) return String(dt);
  char buf[16];
  if (monthYear) snprintf(buf, sizeof(buf), "%s '%02d", MONTHS[m - 1], y % 100);
  else snprintf(buf, sizeof(buf), "%d %s", d, MONTHS[m - 1]);
  return String(buf);
}

// Shares: "100", or "12.5" for fractional holdings.
static String shareCount(double s) {
  char buf[24];
  if (fabs(s - round(s)) < 1e-6) snprintf(buf, sizeof(buf), "%.0f", s);
  else {
    snprintf(buf, sizeof(buf), "%.4f", s);
    String t(buf);
    while (t.endsWith("0")) t.remove(t.length() - 1);
    return t;
  }
  return String(buf);
}

static void text(const GFXfont* font, const String& s, int x, int y) {
  int32_t cx = x, cy = y;
  writeln((GFXfont*)font, s.c_str(), &cx, &cy, framebuffer);
}

static void textRight(const GFXfont* font, const String& s, int rightX, int y) {
  text(font, s, rightX - textWidth(font, s.c_str()), y);
}

// Text on a white patch, so it stays readable over grid lines and the fill.
static void textOnWhite(const GFXfont* font, const String& s, int x, int y) {
  int w = textWidth(font, s.c_str());
  epd_fill_rect(x - 3, y - 20, w + 6, 26, 0xFF, framebuffer);
  text(font, s, x, y);
}

static void dashedHLine(int x0, int x1, int y, uint8_t color) {
  for (int x = x0; x < x1; x += 14) {
    int len = min(8, x1 - x);
    epd_draw_hline(x, y, len, color, framebuffer);
    epd_draw_hline(x, y + 1, len, color, framebuffer);
  }
}

// A "nice" grid step (1, 2 or 5 x 10^n) giving roughly `lines` lines.
static double niceStep(double span, int lines) {
  double raw = span / lines;
  double mag = pow(10.0, floor(log10(raw)));
  double n = raw / mag;
  double nice = n < 1.5 ? 1 : n < 3 ? 2 : n < 7 ? 5 : 10;
  return nice * mag;
}

// Minutes since 9:30 from "YYYY-MM-DD HH:MM:SS" (exchange time), or -1.
static int sessionMinute(const char* dt) {
  if (strlen(dt) < 16) return -1;
  int h = atoi(dt + 11), m = atoi(dt + 14);
  return (h * 60 + m) - (9 * 60 + 30);
}

static void drawChart(const StockScreen& s, int top) {
  const int left = MARGIN_X;
  const int right = EPD_WIDTH - MARGIN_X - CHART_RIGHT_LABEL_W;
  const int bottom = CHART_BOTTOM;
  const StockSeries* ser = s.series;
  const StockQuote* q = s.quote;

  if (!ser || !ser->valid || ser->bars.size() < 2) {
    const char* msg = (ser && ser->valid) ? "Not enough data for this range yet."
                                          : "Loading chart...";
    if (s.statusText && s.statusText[0] && !(ser && ser->valid)) msg = "No chart yet - see below.";
    int32_t mx = (left + right - textWidth((GFXfont*)&FiraSans, msg)) / 2;
    text((GFXfont*)&FiraSans, msg, mx, (top + bottom) / 2);
    return;
  }

  const std::vector<StockBar>& bars = ser->bars;
  const size_t n = bars.size();
  const bool intraday1D = (s.range == RANGE_1D);

  // --- Vertical scale: the data, plus reference lines that belong on it ---
  double lo = bars[0].close, hi = bars[0].close;
  for (const auto& b : bars) {
    lo = min(lo, (double)b.close);
    hi = max(hi, (double)b.close);
  }
  // Previous close on 1D (where the day started from). The IPO line on
  // "Max" (where it all started from). Your cost only if it's already in
  // view - otherwise it would squash the chart into a sliver.
  bool showPrev = intraday1D && q && q->valid && q->prevClose > 0;
  if (showPrev) { lo = min(lo, q->prevClose); hi = max(hi, q->prevClose); }
  bool showRef = s.refPrice > 0 && (s.range == RANGE_MAX ||
                                    (s.refPrice >= lo && s.refPrice <= hi));
  if (showRef) { lo = min(lo, s.refPrice); hi = max(hi, s.refPrice); }
  double span = hi - lo;
  if (span < hi * 0.002) span = max(hi * 0.002, 0.01);  // flat line: give it room
  lo -= span * 0.08;
  hi += span * 0.08;
  // Break-even: the share price at which your holding is worth what you put
  // in, at today's exchange rate. Only drawn if it's already in view.
  double breakEven = (s.shares > 0 && s.invested > 0 && s.fxRate > 0)
                         ? s.invested / s.shares / s.fxRate : 0;
  bool showCost = breakEven > 0 && breakEven >= lo && breakEven <= hi;

  auto yOf = [&](double price) -> int {
    return bottom - (int)lround((price - lo) / (hi - lo) * (bottom - top));
  };
  // 1D is placed by time of day, so a session in progress fills only part
  // of the width. Other ranges are spaced evenly by bar.
  auto xOf = [&](size_t i) -> int {
    if (intraday1D) {
      int m = sessionMinute(bars[i].dt);
      if (m >= 0) {
        if (m > 390) m = 390;
        return left + (int)lround(m / 390.0 * (right - left));
      }
    }
    return left + (int)lround((double)i / (n - 1) * (right - left));
  };

  // --- Area fill under the line ---
  for (size_t i = 1; i < n; i++) {
    int x0 = xOf(i - 1), x1 = xOf(i);
    int y0 = yOf(bars[i - 1].close), y1 = yOf(bars[i].close);
    for (int x = x0; x <= x1; x++) {
      int y = (x1 == x0) ? y1 : y0 + (y1 - y0) * (x - x0) / (x1 - x0);
      if (bottom > y) epd_draw_vline(x, y, bottom - y, GREY_FILL, framebuffer);
    }
  }

  // --- Grid + price scale ---
  double step = niceStep(hi - lo, 4);
  int decimals = step >= 1 ? 0 : step >= 0.1 ? 1 : 2;
  for (double v = ceil(lo / step) * step; v <= hi; v += step) {
    int y = yOf(v);
    if (y < top + 4 || y > bottom - 4) continue;
    epd_draw_hline(left, y, right - left, GREY_GRID, framebuffer);
    char buf[24];
    snprintf(buf, sizeof(buf), "$%.*f", decimals, v);
    text((GFXfont*)&Roboto12, buf, right + 8, y + 8);
  }
  epd_draw_hline(left, bottom, right - left, 0x00, framebuffer);  // baseline

  // --- Reference lines (dashed), labels on a white patch ---
  if (showPrev) {
    int y = yOf(q->prevClose);
    dashedHLine(left, right, y, GREY_REF);
    textOnWhite((GFXfont*)&Roboto12, "Prev close " + money(q->prevClose), left + 6,
                y - 6 < top + 22 ? y + 24 : y - 6);
  }
  if (showRef) {
    int y = yOf(s.refPrice);
    dashedHLine(left, right, y, GREY_REF);
    String lbl = String(s.refLabel) + " " + money(s.refPrice);
    textOnWhite((GFXfont*)&Roboto12, lbl, left + 6, y - 6 < top + 22 ? y + 24 : y - 6);
  }
  if (showCost) {
    int y = yOf(breakEven);
    dashedHLine(left, right, y, GREY_REF);
    String lbl = "Break-even " + money(breakEven);
    int w = textWidth((GFXfont*)&Roboto12, lbl.c_str());
    textOnWhite((GFXfont*)&Roboto12, lbl, right - w - 6, y - 6 < top + 22 ? y + 24 : y - 6);
  }

  // --- The price line, 3px thick, and a dot on the latest price ---
  for (size_t i = 1; i < n; i++) {
    int x0 = xOf(i - 1), x1 = xOf(i);
    int y0 = yOf(bars[i - 1].close), y1 = yOf(bars[i].close);
    epd_draw_line(x0, y0 - 1, x1, y1 - 1, 0x00, framebuffer);
    epd_draw_line(x0, y0, x1, y1, 0x00, framebuffer);
    epd_draw_line(x0, y0 + 1, x1, y1 + 1, 0x00, framebuffer);
  }
  epd_fill_circle(xOf(n - 1), yOf(bars[n - 1].close), 6, 0x00, framebuffer);

  // --- Time labels ---
  auto centredLabel = [&](const String& lbl, int x) {
    int w = textWidth((GFXfont*)&Roboto12, lbl.c_str());
    int lx = x - w / 2;
    if (lx < left) lx = left;
    if (lx + w > right) lx = right - w;
    text((GFXfont*)&Roboto12, lbl, lx, XLABEL_Y);
  };
  if (intraday1D) {
    // Fixed session times, New York time (that's what the bars are in).
    const int mins[] = {0, 90, 180, 270, 360};
    const char* lbls[] = {"9:30am ET", "11:00", "12:30pm", "2:00", "3:30"};
    for (int k = 0; k < 5; k++) {
      int x = left + (int)lround(mins[k] / 390.0 * (right - left));
      epd_draw_vline(x, bottom, 6, 0x00, framebuffer);
      centredLabel(lbls[k], x);
    }
  } else if (s.range == RANGE_5D) {
    // One label at the start of each trading day.
    for (size_t i = 0; i < n; i++) {
      if (i > 0 && strncmp(bars[i].dt, bars[i - 1].dt, 10) == 0) continue;
      int x = xOf(i);
      epd_draw_vline(x, bottom, 6, 0x00, framebuffer);
      centredLabel(shortDate(bars[i].dt), x);
    }
  } else {
    bool long_ = n > 260;  // over ~a year: "Dec '26" reads better than a day
    int labels = n < 5 ? (int)n : 5;
    for (int k = 0; k < labels; k++) {
      size_t i = (labels == 1) ? 0 : (size_t)lround((double)k * (n - 1) / (labels - 1));
      int x = xOf(i);
      epd_draw_vline(x, bottom, 6, 0x00, framebuffer);
      centredLabel(shortDate(bars[i].dt, long_), x);
    }
  }
}

void display_render_stock(const StockScreen& s) {
  if (!framebuffer) return;
  display_begin_frame(s.quiet);   // holds the panel lock - see panel_lock.h

  const StockQuote* q = s.quote;
  bool haveQuote = q && q->valid;

  // --- Header: ticker + company name, List button top-right ---
  String sym = haveQuote ? q->symbol : String(STOCK_DEFAULT_SYMBOL);
  int32_t cx = MARGIN_X, cy = TITLE_Y;
  writeln((GFXfont*)&FiraSans, sym.c_str(), &cx, &cy, framebuffer);

  int btnX = EPD_WIDTH - MARGIN_X - JOIN_BTN_W;
  int btnY = HEADER_BTN_Y;
  if (haveQuote && q->name.length() > 0) {
    int nx = MARGIN_X + textWidth((GFXfont*)&FiraSans, sym.c_str()) + 20;
    String nm = fitText((GFXfont*)&Roboto12, q->name, btnX - BTN_GAP - nx);
    text((GFXfont*)&Roboto12, nm, nx, TITLE_Y);
  }
  display_button(btnX, btnY, JOIN_BTN_W, JOIN_BTN_H, "List", FONT_LARGE);
  display_add_target(TOUCH_LIST_BUTTON, "", btnX - JOIN_TOUCH_PAD, btnY - JOIN_TOUCH_PAD,
                     JOIN_BTN_W + 2 * JOIN_TOUCH_PAD, JOIN_BTN_H + 2 * JOIN_TOUCH_PAD);

  epd_draw_hline(MARGIN_X, TITLE_Y + 14, EPD_WIDTH - 2 * MARGIN_X, 0x00, framebuffer);

  const int rightEdge = EPD_WIDTH - MARGIN_X;

  if (!s.configured) {
    // No API key yet: say how to get one, nothing else to draw.
    const char* lines[] = {
      "This needs a free Twelve Data API key:",
      "",
      "1. Sign up (free) at twelvedata.com",
      "2. Copy the API key from its dashboard",
      "3. On your phone, open the list (Join),",
      "    go to 'Share price' and paste it in.",
    };
    int y = 150;
    for (const char* line : lines) {
      text((GFXfont*)&FiraSans, line, MARGIN_X, y);
      y += LINE_HEIGHT;
    }
    display_end_frame();
    return;
  }

  int chartTop = 176;
  if (haveQuote) {
    // --- Price + day change ---
    String price = money(q->price, false, s.priceSymbol);
    text((GFXfont*)&FiraSans, price, MARGIN_X, 118);
    int px = MARGIN_X + textWidth((GFXfont*)&FiraSans, price.c_str()) + 28;
    String chg = (q->change >= 0 ? "+" : "-") + withCommas(q->change, 2) +
                 " (" + pct(q->changePct) + ")";
    text((GFXfont*)&FiraSans, chg, px, 118);

    // --- Market state + when we last checked, right-aligned ---
    String state = q->marketOpen ? String("Market open")
                                 : "Market closed (" + shortDate(q->date.c_str()) + ")";
    textRight((GFXfont*)&Roboto12, state, rightEdge, 104);
    if (q->fetchedAt > 0) {
      struct tm t;
      localtime_r(&q->fetchedAt, &t);
      int h12 = t.tm_hour % 12 == 0 ? 12 : t.tm_hour % 12;
      char buf[32];
      snprintf(buf, sizeof(buf), "Updated %d:%02d%s", h12, t.tm_min, t.tm_hour < 12 ? "am" : "pm");
      textRight((GFXfont*)&Roboto12, buf, rightEdge, 128);
    }

    // --- Day stats + vs reference (IPO) ---
    String stats = "Open " + withCommas(q->open, 2) + "    High " + withCommas(q->high, 2) +
                   "    Low " + withCommas(q->low, 2) + "    Vol " + volume(q->volume);
    if (s.refPrice > 0) {
      stats += String("    ") + s.refLabel + " " + money(s.refPrice) + ": " +
               pct((q->price - s.refPrice) / s.refPrice * 100.0);
    }
    text((GFXfont*)&Roboto12, fitText((GFXfont*)&Roboto12, stats, rightEdge - MARGIN_X),
         MARGIN_X, 156);

    // --- Your position, in your own currency ---
    // Value = shares x price x exchange rate. P&L = value - what you put in
    // (share cost only - brokerage isn't included, so it's slightly flattering).
    if (s.shares > 0) {
      String pos = shareCount(s.shares) + (s.shares == 1 ? " share: " : " shares: ");
      if (s.fxRate > 0) {
        double value = s.shares * q->price * s.fxRate;
        pos += money(value, false, s.homeSymbol);
        if (s.invested > 0) {
          pos += "  |  P&L " + money(value - s.invested, true, s.homeSymbol) + " (" +
                 pct((value - s.invested) / s.invested * 100.0) + ")";
        }
        pos += "  |  Today " + money(s.shares * q->change * s.fxRate, true, s.homeSymbol);
      } else {
        // Exchange rate not downloaded yet - show what we can, in the
        // stock's currency, rather than nothing.
        pos += money(s.shares * q->price, false, s.priceSymbol) +
               "  |  P&L waiting for exchange rate";
      }
      text((GFXfont*)&Roboto12, fitText((GFXfont*)&Roboto12, pos, rightEdge - MARGIN_X),
           MARGIN_X, 184);
      chartTop = 204;
    }
  } else {
    text((GFXfont*)&FiraSans, "Getting the price...", MARGIN_X, 118);
  }

  drawChart(s, chartTop);

  // --- Range buttons, bottom right; the current one shaded ---
  int bx = rightEdge - RANGE_COUNT * RANGE_BTN_W - (RANGE_COUNT - 1) * RANGE_BTN_GAP;
  const int rangeLeft = bx;
  for (int r = 0; r < RANGE_COUNT; r++) {
    if (r == s.range) {
      epd_fill_rect(bx, RANGE_BTN_Y, RANGE_BTN_W, RANGE_BTN_H, GREY_BTN, framebuffer);
      epd_draw_rect(bx + 1, RANGE_BTN_Y + 1, RANGE_BTN_W - 2, RANGE_BTN_H - 2, 0x00, framebuffer);
    }
    epd_draw_rect(bx, RANGE_BTN_Y, RANGE_BTN_W, RANGE_BTN_H, 0x00, framebuffer);
    const char* lbl = stock_range_label((StockRange)r);
    if (r == s.range) {
      // Glyphs paint their own background (white by default), which would
      // leave a white box on the grey button - so tell the font it's grey.
      FontProperties props = {};
      props.fg_color = 0;
      props.bg_color = GREY_BTN >> 4;
      props.fallback_glyph = 0;
      props.flags = 0;
      int32_t lx = bx + (RANGE_BTN_W - textWidth((GFXfont*)&FiraSans, lbl)) / 2;
      int32_t ly = RANGE_BTN_Y + RANGE_BTN_BASELINE;
      write_mode((GFXfont*)&FiraSans, lbl, &lx, &ly, framebuffer, BLACK_ON_WHITE, &props);
    } else {
      drawButtonLabel(bx, RANGE_BTN_W, RANGE_BTN_Y + RANGE_BTN_BASELINE, lbl);
    }
    // Touch areas tile edge to edge (gaps split between neighbours), so a
    // tap between two buttons still lands on one of them.
    TouchTarget t;
    t.type = TOUCH_STOCK_RANGE;
    t.id = String(r);
    t.x = bx - (r == 0 ? JOIN_TOUCH_PAD : RANGE_BTN_GAP / 2);
    t.y = RANGE_BTN_Y - JOIN_TOUCH_PAD;
    t.w = RANGE_BTN_W + RANGE_BTN_GAP;
    t.h = EPD_HEIGHT - t.y;
    g_touch_targets.push_back(t);
    bx += RANGE_BTN_W + RANGE_BTN_GAP;
  }

  // --- Status (updating / error) or a hint, bottom left ---
  String foot = (s.statusText && s.statusText[0]) ? String(s.statusText)
                                                  : String("Pinch or tap to zoom");
  if (!s.sameCurrency && s.fxRate > 0 && s.shares > 0 && !(s.statusText && s.statusText[0])) {
    char fx[40];
    snprintf(fx, sizeof(fx), "      %s1 = %s%.4f", s.priceSymbol, s.homeSymbol, s.fxRate);
    foot += fx;
  }
  foot = fitText((GFXfont*)&Roboto12, foot, rangeLeft - BTN_GAP - MARGIN_X);
  text((GFXfont*)&Roboto12, foot, MARGIN_X, 515);

  display_end_frame();
}

bool display_hit_test(int x, int y, TouchTarget& outTarget) {
  // No global padding: any slop is baked into each target's own rect, so
  // tiled favorite cells don't overlap each other.
  for (const auto& t : g_touch_targets) {
    if (x >= t.x && x < t.x + t.w &&
        y >= t.y && y < t.y + t.h) {
      outTarget = t;
      return true;
    }
  }
  return false;
}

void display_sleep() {
  epd_poweroff();
}
