#pragma once

#include "flex/FlexFrameBuilder.h"
#include "flex/FlexFrameTime.h"

// Supplies the content of each transmitted FLEX frame.
class IFrameSource {
public:
  virtual ~IFrameSource() = default;

  // Produces the D-space bits of the frame at `frameTime`. Called once per frame, in frame order,
  // from the transmitter task, about two frames before the frame goes on air.
  virtual void getFrameBits(const FlexFrameTime&, FlexFrameBuilder::FrameBits& outBits) = 0;
};
