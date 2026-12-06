#include "ambient/BroadcastScheduler.h"

#include "ambient/AmbientRecords.h"
#include "common/Log.h"

namespace {

constexpr const char* kTag = "Broadcast";

} // namespace

void BroadcastScheduler::getFrameBits(const FlexFrameTime& frameTime, FlexFrameBuilder::FrameBits& outBits) {
  m_frameBuilder.clear();
  m_message.clear();

  const size_t maxMessageLength = m_frameBuilder.maxTextLengthForNextMessage();
  for (IRecordSource* recordSource : m_recordSources) {
    if (recordSource->appendRecords(frameTime, m_message, maxMessageLength) == IRecordSource::Continuation::kEndMessage)
      break;
  }

  if (!m_message.empty()) {
    const FlexFrameBuilder::AddMessageResult result = m_frameBuilder.addMessage(AmbientRecords::kDataAddress, m_message);
    if (result == FlexFrameBuilder::AddMessageResult::kAdded) {
      LOG_DEBUG(kTag, "cycle %u frame %u: data message (%zu chars) %s", static_cast<unsigned>(frameTime.cycle()), static_cast<unsigned>(frameTime.frame()), m_message.size(), m_message.c_str());
    } else {
      LOG_ERROR(kTag, "cycle %u frame %u: data message rejected (%d): %s", static_cast<unsigned>(frameTime.cycle()), static_cast<unsigned>(frameTime.frame()), static_cast<int>(result), m_message.c_str());
      m_message.clear();
    }
  }

  m_frameBuilder.getFrameBits(frameTime, outBits);
}
