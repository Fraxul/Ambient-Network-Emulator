#pragma once

#include "flex/FlexFrameTime.h"

#include <cstddef>
#include <string>

// A producer of Ambient records (time sync, weather, ...) for the data-address message that the
// BroadcastScheduler composes for each frame.
class IRecordSource {
public:
  enum class Continuation {
    kContinue, // later sources may append to this frame's message
    kEndMessage, // nothing else may go into this frame's message
  };

  virtual ~IRecordSource() = default;

  // Appends records for the frame at `frameTime` to `message`, keeping message.size() at or below
  // `maxMessageLength`. Called once per frame, in frame order, from the transmitter task,
  // about two frames before the frame goes on air. Sources are asked in registration order.
  virtual Continuation appendRecords(const FlexFrameTime&, std::string& message, size_t maxMessageLength) = 0;
};
