#include "ambient/TimeSyncSource.h"

#include "ambient/AmbientRecords.h"
#include "common/Log.h"

namespace {

constexpr const char* kTag = "TimeSync";

} // namespace

IRecordSource::Continuation TimeSyncSource::appendRecords(const FlexFrameTime& frameTime, std::string& message, size_t maxMessageLength) {
  const bool isFirstRecord = !m_hasSentFirstRecord;
  if (!isFirstRecord && !frameTime.isFirstFrameOfMinute())
    return Continuation::kContinue;

  if (!message.empty() || maxMessageLength - message.size() < AmbientRecords::kTimeRecordLength) {
    LOG_WARNING(kTag, "no room for the time record (message already holds %zu characters)", message.size());
    return Continuation::kContinue;
  }

  const std::optional<USTimeZone> zone = timeZone();
  const bool isDaylightSavingTime = zone && zone->isDaylightSavingTime(frameTime.startUnixMs() / 1000);
  message += AmbientRecords::timeRecord(frameTime, m_maxAgeMinutes, isDaylightSavingTime);
  m_hasSentFirstRecord = true;
  return isFirstRecord ? Continuation::kEndMessage : Continuation::kContinue;
}

void TimeSyncSource::setTimeZone(const std::optional<USTimeZone>& zone) {
  const std::lock_guard<std::mutex> lock(m_timeZoneMutex);
  m_timeZone = zone;
}

std::optional<USTimeZone> TimeSyncSource::timeZone() const {
  const std::lock_guard<std::mutex> lock(m_timeZoneMutex);
  return m_timeZone;
}
