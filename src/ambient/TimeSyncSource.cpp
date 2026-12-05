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

  message += AmbientRecords::timeRecord(frameTime, m_maxAgeMinutes, m_isDaylightSavingTime);
  m_hasSentFirstRecord = true;
  return isFirstRecord ? Continuation::kEndMessage : Continuation::kContinue;
}
