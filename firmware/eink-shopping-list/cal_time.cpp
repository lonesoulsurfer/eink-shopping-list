#include "cal_time.h"
#include <time.h>

int64_t cal_days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}

void cal_civil_from_days(int64_t z, int& y, int& m, int& d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = (int)(doy - (153 * mp + 2) / 5 + 1);
  m = (int)(mp < 10 ? mp + 3 : mp - 9);
  y = (int)((int64_t)yoe + era * 400 + (m <= 2));
}

int cal_weekday(int64_t days) {
  int64_t w = (days + 4) % 7;   // 1970-01-01 was a Thursday
  return (int)(w < 0 ? w + 7 : w);
}

int cal_days_in_month(int y, int m) {
  static const int dim[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m == 2) {
    bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    return leap ? 29 : 28;
  }
  return dim[m - 1];
}

CalMin cal_utc_to_local(CalMin utcMin) {
  time_t t = (time_t)(utcMin * 60);
  struct tm lt;
  localtime_r(&t, &lt);
  return cal_days_from_civil(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday) * MIN_PER_DAY +
         lt.tm_hour * 60 + lt.tm_min;
}

CalMin cal_local_to_utc(CalMin localMin) {
  int y, m, d;
  cal_civil_from_days(cal_day_of(localMin), y, m, d);
  int mod = cal_minute_of_day(localMin);
  struct tm lt = {};
  lt.tm_year = y - 1900;
  lt.tm_mon = m - 1;
  lt.tm_mday = d;
  lt.tm_hour = mod / 60;
  lt.tm_min = mod % 60;
  lt.tm_isdst = -1;   // let the C library work out DST for that date
  time_t t = mktime(&lt);
  return (CalMin)(t / 60);
}

CalMin cal_now_local() {
  return cal_utc_to_local((CalMin)(time(nullptr) / 60));
}
