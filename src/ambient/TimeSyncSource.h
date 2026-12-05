#pragma once

#include "ambient/IRecordSource.h"

#include <cstdint>

// Emits the '!T' time record: in the first frame after startup, then in the first frame of every
// minute.
//
// The first time sync after the Flurry powers up makes its PIC rewrite every city slot in its
// EEPROM, which takes a few seconds and loses the rest of that frame, so the first record goes
// out alone. Must be registered first: '!T' has to start its message.
class TimeSyncSource final : public IRecordSource {
public:
  Continuation appendRecords(const FlexFrameTime&, std::string& message, size_t maxMessageLength) override;

  void setMaxAgeMinutes(uint32_t maxAgeMinutes) { m_maxAgeMinutes = maxAgeMinutes; }
  void setDaylightSavingTime(bool isDaylightSavingTime) { m_isDaylightSavingTime = isDaylightSavingTime; }

private:
  bool m_hasSentFirstRecord = false;
  uint32_t m_maxAgeMinutes = 5;
  bool m_isDaylightSavingTime = false;
};
