#pragma once

// Device settings that rarely need changing. Nothing personal goes here:
// WiFi, calendar link, email, Pushover and the wireless-update password are
// all entered on the board's setup page (see wifi_setup.h), not in code.

// Firmware version: shown at the bottom of the phone web app and printed
// to the Serial Monitor at startup. Bump it for each release.
#define FIRMWARE_VERSION "2.1.0"
// Must match INO_BUILD in eink-shopping-list.ino - see the check there.
#define FIRMWARE_BUILD 210

// Network name: the web app is at http://househelper.local
// Change it if you run more than one board on the same network.
// (Letters, digits and '-' only - no spaces.)
#define MDNS_HOSTNAME "househelper"

// The open WiFi hotspot the board makes for first-time setup.
#define SETUP_HOTSPOT_NAME "HouseHelper-Setup"

// Screen orientation. 1 = rotated 180 degrees, so the USB-C port is on the
// LEFT when the screen is the right way up. 0 = the panel's native
// orientation (USB-C on the right). Touch is flipped to match automatically.
#define SCREEN_ROTATE_180 1

// Time zone: set in the phone web app (Calendar section) - it's used for
// the calendar and the stock screen's "Updated 6:12pm" line. A fresh board
// starts on Sydney/Melbourne/Canberra time.

// Stock screen. The ticker can be changed in the web app; this is the one a
// fresh board starts with. The reference line ("IPO $83") is only drawn
// while that ticker is showing - set STOCK_REF_PRICE to 0 to turn it off.
#define STOCK_DEFAULT_SYMBOL "ANT"
#define STOCK_REF_PRICE 83.0
#define STOCK_REF_LABEL "IPO"

// The currency your money is in. The amount you invested is entered in this
// currency, and your holding's value and profit/loss are shown in it,
// converted from the share price with a live exchange rate (one extra API
// call an hour). If it's the same as the stock's currency (e.g. "USD" for a
// US share), no conversion is done.
#define HOME_CURRENCY "AUD"
#define HOME_CURRENCY_SYMBOL "A$"

// Calendar times: 0 = "9:30am", 1 = "09:30".
#define CALENDAR_24_HOUR 0

// Calendar weeks start on: 1 = Monday (Australia, UK, Europe), 0 = Sunday (US).
#define CALENDAR_WEEK_STARTS_MONDAY 1

// Calendar screens go back to the shopping list after this many minutes
// without a tap. 0 = never: whatever's on screen stays there (the 3-day
// view rolls over to the new day at midnight). Note that while a calendar
// screen is up, items added from phones are saved but only appear on the
// board once someone taps List.
#define CALENDAR_RETURN_TO_LIST_MINUTES 0
