#pragma once
// Calendar time helpers. Plain C++ (no Arduino headers) so the same code
// runs on the ESP32 and in the desktop test harness.
//
// Times are kept as "minutes since 1970-01-01 00:00" on a WALL CLOCK -
// either the board's local wall clock or UTC, depending on context. That
// makes them sortable integers with no time zone baked in. Converting
// between the two uses the C library's local time zone, which the board
// sets from a POSIX TZ string (setenv("TZ", ...) + tzset()), exactly like
// the test harness does on Linux.
#include <stdint.h>

typedef int64_t CalMin;   // wall-clock minutes since 1970-01-01

static const CalMin MIN_PER_DAY = 1440;

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's
// algorithm - exact for any year we care about).
int64_t cal_days_from_civil(int y, int m, int d);
void cal_civil_from_days(int64_t days, int& y, int& m, int& d);

// 0 = Sunday ... 6 = Saturday
int cal_weekday(int64_t days);
int cal_days_in_month(int y, int m);

inline int64_t cal_day_of(CalMin t) {           // floor division
  return t >= 0 ? t / MIN_PER_DAY : -((-t + MIN_PER_DAY - 1) / MIN_PER_DAY);
}
inline int cal_minute_of_day(CalMin t) { return (int)(t - cal_day_of(t) * MIN_PER_DAY); }

// UTC wall minutes <-> board-local wall minutes, using the current TZ.
CalMin cal_utc_to_local(CalMin utcMin);
CalMin cal_local_to_utc(CalMin localMin);

// Board-local "now", from the system clock (NTP-set on the board).
CalMin cal_now_local();
