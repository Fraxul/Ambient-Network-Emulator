#pragma once

#include "ambient/IRecordSource.h"
#include "flex/FlexFrameBuilder.h"
#include "flex/IFrameSource.h"

#include <string>
#include <vector>

// Composes each frame's content: one message to the Ambient data address, built from the
// registered record sources in registration order. Frames with no records carry no message.
class BroadcastScheduler final : public IFrameSource {
public:
  // `recordSource` must outlive the scheduler.
  void addRecordSource(IRecordSource* recordSource) { m_recordSources.push_back(recordSource); }

  void getFrameBits(const FlexFrameTime&, FlexFrameBuilder::FrameBits& outBits) override;

  // The data message composed by the last getFrameBits() call (empty if none).
  const std::string& lastDataMessage() const { return m_message; }

private:
  std::vector<IRecordSource*> m_recordSources;
  FlexFrameBuilder m_frameBuilder;
  std::string m_message;
};
