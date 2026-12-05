#include "flex/FlexFrameTime.h"

#include "common/IntegerMath.h"

FlexFrameTime FlexFrameTime::containing(int64_t unixMs) {
  return FlexFrameTime(floorDivide(unixMs, kFrameDurationMs));
}

FlexFrameTime FlexFrameTime::firstStartingAtOrAfter(int64_t unixMs) {
  return FlexFrameTime(-floorDivide(-unixMs, kFrameDurationMs));
}

int64_t FlexFrameTime::frameOfHour() const {
  const int64_t remainder = m_frameIndex % kFramesPerHour;
  return remainder < 0 ? remainder + kFramesPerHour : remainder;
}
