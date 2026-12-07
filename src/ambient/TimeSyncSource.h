#pragma once

#include "ambient/IRecordSource.h"
#include "common/USTimeZone.h"

#include <cstdint>
#include <mutex>
#include <optional>

// Emits the '!T' time record: in the first frame after startup, then in the first frame of every
// minute.
//
// The first time sync after the Flurry powers up makes its PIC rewrite every city slot in its
// EEPROM, which takes a few seconds and loses the rest of that frame, so the first record goes
// out alone. Must be registered first: '!T' has to start its message.
//
// Each record's daylight-saving flag says whether DST is in effect, at the time of its frame, in
// the time zone set with setTimeZone() (the weather location's); without one it is off.
// setTimeZone() may be called from any task.
class TimeSyncSource final : public IRecordSource {
public:
  Continuation appendRecords(const FlexFrameTime&, std::string& message, size_t maxMessageLength) override;

  void setMaxAgeMinutes(uint32_t maxAgeMinutes) { m_maxAgeMinutes = maxAgeMinutes; }
  void setTimeZone(const std::optional<USTimeZone>&);
  std::optional<USTimeZone> timeZone() const;

private:
  bool m_hasSentFirstRecord = false;
  uint32_t m_maxAgeMinutes = 5;
  mutable std::mutex m_timeZoneMutex;
  std::optional<USTimeZone> m_timeZone;
};
