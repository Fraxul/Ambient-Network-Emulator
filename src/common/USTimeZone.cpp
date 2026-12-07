#include "common/USTimeZone.h"

#include "common/IntegerMath.h"
#include "common/UTCDateTime.h"

namespace {

struct ZoneEntry {
  std::string_view name;
  int32_t standardUTCOffsetHours;
  bool observesDaylightSavingTime;
};

// Every IANA zone used in the US and its territories (current rules; zones that differ only in
// their history share a rule here).
constexpr ZoneEntry kZones[] = {
  {              "America/New_York",  -5,  true},
  {               "America/Detroit",  -5,  true},
  {   "America/Kentucky/Louisville",  -5,  true},
  {   "America/Kentucky/Monticello",  -5,  true},
  {  "America/Indiana/Indianapolis",  -5,  true},
  {     "America/Indiana/Vincennes",  -5,  true},
  {       "America/Indiana/Winamac",  -5,  true},
  {       "America/Indiana/Marengo",  -5,  true},
  {    "America/Indiana/Petersburg",  -5,  true},
  {         "America/Indiana/Vevay",  -5,  true},
  {               "America/Chicago",  -6,  true},
  {     "America/Indiana/Tell_City",  -6,  true},
  {          "America/Indiana/Knox",  -6,  true},
  {             "America/Menominee",  -6,  true},
  {   "America/North_Dakota/Center",  -6,  true},
  {"America/North_Dakota/New_Salem",  -6,  true},
  {   "America/North_Dakota/Beulah",  -6,  true},
  {                "America/Denver",  -7,  true},
  {                 "America/Boise",  -7,  true},
  {               "America/Phoenix",  -7, false},
  {           "America/Los_Angeles",  -8,  true},
  {             "America/Anchorage",  -9,  true},
  {                "America/Juneau",  -9,  true},
  {                 "America/Sitka",  -9,  true},
  {            "America/Metlakatla",  -9,  true},
  {               "America/Yakutat",  -9,  true},
  {                  "America/Nome",  -9,  true},
  {                  "America/Adak", -10,  true},
  {              "Pacific/Honolulu", -10, false},
  {           "America/Puerto_Rico",  -4, false},
  {             "America/St_Thomas",  -4, false},
  {                  "Pacific/Guam",  10, false},
  {                "Pacific/Saipan",  10, false},
  {             "Pacific/Pago_Pago", -11, false},
};

constexpr int64_t kSecondsPerDay = 86400;
constexpr int64_t kSecondsPerHour = 3600;

// Days since 1970-01-01 of the n-th (1-based) Sunday of a month.
int64_t nthSunday(int32_t year, uint8_t month, int32_t n) {
  const int64_t firstDay = UTCDateTime{year, month, 1, 0, 0, 0}.toUnixSeconds() / kSecondsPerDay;
  const int64_t weekday = firstDay + 4 - 7 * floorDivide(firstDay + 4, 7); // 1970-01-01 was a Thursday; Sunday = 0
  return firstDay + (7 - weekday) % 7 + 7 * (n - 1);
}

} // namespace

std::optional<USTimeZone> USTimeZone::fromIANAName(std::string_view name) {
  for (const ZoneEntry& zone : kZones) {
    if (zone.name == name)
      return USTimeZone{zone.standardUTCOffsetHours * 60, zone.observesDaylightSavingTime};
  }
  return std::nullopt;
}

bool USTimeZone::isDaylightSavingTime(int64_t unixSeconds) const {
  if (!observesDaylightSavingTime)
    return false;
  const int64_t standardOffsetSeconds = int64_t{standardUTCOffsetMinutes} * 60;
  const int32_t year = UTCDateTime::fromUnixSeconds(unixSeconds + standardOffsetSeconds).year;
  // Both transitions, in UTC: 2:00 standard time in March, 2:00 daylight time (1:00 standard) in
  // November.
  const int64_t start = nthSunday(year, 3, 2) * kSecondsPerDay + 2 * kSecondsPerHour - standardOffsetSeconds;
  const int64_t end = nthSunday(year, 11, 1) * kSecondsPerDay + 1 * kSecondsPerHour - standardOffsetSeconds;
  return unixSeconds >= start && unixSeconds < end;
}

int32_t USTimeZone::utcOffsetMinutes(int64_t unixSeconds) const { return standardUTCOffsetMinutes + (isDaylightSavingTime(unixSeconds) ? 60 : 0); }
