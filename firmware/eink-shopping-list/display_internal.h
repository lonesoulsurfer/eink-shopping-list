#pragma once
// Drawing helpers shared by display_render.cpp (list, QR, setup, picker) and
// display_calendar.cpp (calendar screens). Not for use outside the display
// code.
//
// The fonts live in display_render.cpp only: each font header defines its
// glyph data, so including one in two .cpp files would store it twice in
// flash.
#include "display_render.h"
#include "epd_driver.h"

extern const GFXfont* const FONT_LARGE;    // FiraSans    - line 50, caps 29px, Latin-1
extern const GFXfont* const FONT_MEDIUM;   // Roboto 18pt - line 44, caps 26px, ASCII
extern const GFXfont* const FONT_SMALL;    // Roboto 12pt - line 29, caps 19px, ASCII

// Height of a capital letter, for centring text vertically in a box.
int font_cap_height(const GFXfont* font);

// Panel greys: 0x00 black ... 0xF0 white (only the top 4 bits are used).
static const uint8_t GREY_BLACK = 0x00;
static const uint8_t GREY_DARK = 0x60;
static const uint8_t GREY_MID = 0xA0;
static const uint8_t GREY_LIGHT = 0xD0;
static const uint8_t GREY_WHITE = 0xF0;

uint8_t* display_fb();

// Starts a redraw: clears the framebuffer and forgets the previous screen's
// touch targets. Normally also clears the panel (the full black/white flash).
// quiet = true skips that and only changes the pixels that differ from what's
// on screen - for timed updates of the same screen (see display_render.cpp).
void display_begin_frame(bool quiet = false);
// Sends the framebuffer to the panel (rotating it if SCREEN_ROTATE_180).
void display_end_frame();

void display_add_target(TouchTargetType type, const String& id, int x, int y, int w, int h);

int display_text_width(const GFXfont* font, const char* s);
// Shortens with "..." to fit maxW pixels.
String display_fit_text(const GFXfont* font, const String& text, int maxW);

// Draws text with its baseline at y. fg/bg are panel greys; bg MUST match
// what's underneath - the font code paints each letter's box in bg.
void display_text(const GFXfont* font, const char* s, int x, int y,
                  uint8_t fg = GREY_BLACK, uint8_t bg = GREY_WHITE);

// A button with its label centred both ways. filled = black with white text.
void display_button(int x, int y, int w, int h, const char* label, const GFXfont* font,
                    bool filled = false);
