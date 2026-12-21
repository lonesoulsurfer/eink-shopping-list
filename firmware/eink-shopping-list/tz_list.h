#pragma once
// Time zones offered on the setup page and in the phone app.
//
// posix: the rule string the ESP32's clock understands (daylight saving
//        dates included).
// names: every IANA name that follows exactly those rules, space-separated.
//        Only used to tell whether a calendar event was created in a
//        different zone (see IcalParser) - an event in "Australia/Melbourne"
//        on a board set to Sydney is not "different".
//
// Anyone outside this list picks "Other" in the phone app and types a POSIX
// rule string (e.g. from github.com/nayarsystems/posix_tz_db).

struct TimeZoneOption {
  const char* label;
  const char* posix;
  const char* names;
};

static const TimeZoneOption TIME_ZONES[] = {
  {"Sydney, Melbourne, Canberra, Hobart", "AEST-10AEDT,M10.1.0,M4.1.0/3",
   "Australia/Sydney Australia/Melbourne Australia/Hobart Australia/Canberra Australia/ACT "
   "Australia/NSW Australia/Victoria Australia/Tasmania Australia/Currie"},
  {"Brisbane (Queensland)", "AEST-10", "Australia/Brisbane Australia/Lindeman Australia/Queensland"},
  {"Adelaide", "ACST-9:30ACDT,M10.1.0,M4.1.0/3", "Australia/Adelaide Australia/Broken_Hill Australia/South"},
  {"Darwin", "ACST-9:30", "Australia/Darwin Australia/North"},
  {"Perth", "AWST-8", "Australia/Perth Australia/West"},
  {"New Zealand", "NZST-12NZDT,M9.5.0,M4.1.0/3", "Pacific/Auckland NZ Antarctica/McMurdo"},
  {"UK & Ireland", "GMT0BST,M3.5.0/1,M10.5.0", "Europe/London GB Europe/Belfast Europe/Guernsey Europe/Isle_of_Man Europe/Jersey"},
  {"Central Europe (Paris, Berlin, Rome...)", "CET-1CEST,M3.5.0,M10.5.0/3",
   "Europe/Paris Europe/Berlin Europe/Rome Europe/Madrid Europe/Amsterdam Europe/Brussels "
   "Europe/Vienna Europe/Zurich Europe/Stockholm Europe/Oslo Europe/Copenhagen Europe/Prague "
   "Europe/Warsaw Europe/Budapest CET"},
  {"US Eastern", "EST5EDT,M3.2.0,M11.1.0", "America/New_York America/Detroit America/Toronto US/Eastern EST5EDT"},
  {"US Central", "CST6CDT,M3.2.0,M11.1.0", "America/Chicago America/Winnipeg US/Central CST6CDT"},
  {"US Mountain", "MST7MDT,M3.2.0,M11.1.0", "America/Denver America/Edmonton US/Mountain MST7MDT"},
  {"US Arizona", "MST7", "America/Phoenix US/Arizona"},
  {"US Pacific", "PST8PDT,M3.2.0,M11.1.0", "America/Los_Angeles America/Vancouver US/Pacific PST8PDT"},
  {"UTC", "UTC0", "UTC Etc/UTC GMT Etc/GMT"},
};

static const int TIME_ZONE_COUNT = sizeof(TIME_ZONES) / sizeof(TIME_ZONES[0]);
static const int TIME_ZONE_CUSTOM = -1;   // "Other": the custom POSIX string is used
