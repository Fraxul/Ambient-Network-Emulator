#include "ambient/AmbientRecords.h"

#include "common/UTCDateTime.h"

#include <array>
#include <cassert>

namespace AmbientRecords {

char base94Digit(uint32_t value) {
  assert(value <= 93);
  return static_cast<char>(kFirstRecordCharacter + value);
}

std::string timeRecord(const FlexFrameTime& frameTime, uint32_t maxAgeMinutes, bool isDaylightSavingTime) {
  const UTCDateTime utc = UTCDateTime::fromUnixSeconds(frameTime.startUnixMs() / 1000);

  // Field layout decoded from the PIC firmware (0x3B38).
  std::array<uint32_t, 12> fields{};
  fields[0] = frameTime.minuteOfHour(); // minute the record was composed
  fields[1] = maxAgeMinutes; // reject if older than this
  fields[2] = isDaylightSavingTime ? 0 : 0x08; // bit 3 set: standard time
  fields[3] = 0; // unused
  fields[4] = 0; // extra 1/64-minute correction
  fields[5] = 0; // extra minute correction
  fields[6] = static_cast<uint32_t>(utc.year - 2005);
  fields[7] = utc.day;
  fields[8] = utc.month;
  fields[9] = utc.hour;
  uint32_t sum = 0;
  for (size_t i = 0; i < 10; ++i)
    sum += fields[i];
  sum %= 4096;
  fields[10] = sum >> 6;
  fields[11] = sum & 0x3F;

  std::string record = "!T";
  record.reserve(kTimeRecordLength);
  for (uint32_t field : fields)
    record += base94Digit(field);
  return record;
}

} // namespace AmbientRecords
