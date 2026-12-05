#pragma once

#include "flex/FlexAddress.h"
#include "flex/FlexFrameTime.h"

#include <cstdint>
#include <string>

// Encoders for the Ambient Information Network payload records understood by the Flurry's PIC
// (docs/FLEX_generator_spec.md section 8; reference: docs/tools/flex_gen.py).
namespace AmbientRecords {

// The two FLEX long addresses the Flurry listens to.
constexpr FlexAddress kDataAddress{0x00296E, 0x1FFFDA}; // weather + time records (capcode 3291502)
constexpr FlexAddress kPersonalAddress{0x0012A1, 0x1FFFD9}; // personal messages (capcode 3318433)

// Ambient records only use characters 0x20-0x7D.
constexpr char kFirstRecordCharacter = 0x20;
constexpr char kLastRecordCharacter = 0x7D;

// Base-94 digit: 0-93 -> 0x20-0x7D.
char base94Digit(uint32_t value);

// Length of a time record, in characters.
constexpr size_t kTimeRecordLength = 14;

// '!T' time record for the frame that carries it. The PIC takes the UTC date and hour from the
// record and the minute/second from the frame's cycle/frame numbers. The record is rejected if
// it is older than `maxAgeMinutes`. With `isDaylightSavingTime` set, the PIC adds an hour in
// DST-capable time zones.
// Must be the first record of its message.
std::string timeRecord(const FlexFrameTime&, uint32_t maxAgeMinutes, bool isDaylightSavingTime);

} // namespace AmbientRecords
