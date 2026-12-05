#include "common/UTCDateTime.h"

#include "common/IntegerMath.h"

// Day-number conversions follow Howard Hinnant's public-domain algorithms
// (http://howardhinnant.github.io/date_algorithms.html).

namespace {

constexpr int64_t kSecondsPerDay = 86400;


int64_t daysFromCivil(int64_t year, uint32_t month, uint32_t day) {
  year -= month <= 2 ? 1 : 0;
  const int64_t era = floorDivide(year, 400);
  const int64_t yearOfEra = year - era * 400;
  const int64_t dayOfYear = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
  const int64_t dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
  return era * 146097 + dayOfEra - 719468;
}

} // namespace

UTCDateTime UTCDateTime::fromUnixSeconds(int64_t unixSeconds) {
  const int64_t days = floorDivide(unixSeconds, kSecondsPerDay);
  const int64_t secondOfDay = unixSeconds - days * kSecondsPerDay;

  const int64_t shiftedDays = days + 719468;
  const int64_t era = floorDivide(shiftedDays, 146097);
  const int64_t dayOfEra = shiftedDays - era * 146097;
  const int64_t yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
  const int64_t dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
  const int64_t monthIndex = (5 * dayOfYear + 2) / 153; // March = 0
  const int64_t day = dayOfYear - (153 * monthIndex + 2) / 5 + 1;
  const int64_t month = monthIndex < 10 ? monthIndex + 3 : monthIndex - 9;
  const int64_t year = yearOfEra + era * 400 + (month <= 2 ? 1 : 0);

  UTCDateTime result;
  result.year = static_cast<int32_t>(year);
  result.month = static_cast<uint8_t>(month);
  result.day = static_cast<uint8_t>(day);
  result.hour = static_cast<uint8_t>(secondOfDay / 3600);
  result.minute = static_cast<uint8_t>((secondOfDay / 60) % 60);
  result.second = static_cast<uint8_t>(secondOfDay % 60);
  return result;
}

int64_t UTCDateTime::toUnixSeconds() const {
  return daysFromCivil(year, month, day) * kSecondsPerDay + hour * 3600 + minute * 60 + second;
}
