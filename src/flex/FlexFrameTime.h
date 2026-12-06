#pragma once

#include "common/IntegerMath.h"

#include <cstdint>

// Position of one FLEX frame on the UTC time grid.
//
// Frame f of cycle c starts at hh:00:00 + c * 240 s + f * 1.875 s (UTC). An hour holds exactly
// 1920 frames, so every hour boundary (and the Unix epoch) is a frame boundary and frames can be
// numbered continuously from the epoch: frameIndex = unixMilliseconds / 1875.
class FlexFrameTime {
public:
  static constexpr int64_t kFrameDurationMs = 1875;
  static constexpr uint32_t kFramesPerCycle = 128;
  static constexpr uint32_t kCyclesPerHour = 15;
  static constexpr uint32_t kFramesPerHour = kFramesPerCycle * kCyclesPerHour;
  static constexpr uint32_t kFramesPerMinute = 32;
  static constexpr int64_t kMillisecondsPerDay = 86400 * 1000;
  static_assert(kFramesPerHour * kFrameDurationMs == 3600 * 1000, "frames must tile an hour exactly");
  static_assert(kFramesPerMinute * kFrameDurationMs == 60 * 1000, "frames must tile a minute exactly");
  static_assert(kMillisecondsPerDay % kFrameDurationMs == 0, "frames must tile a day exactly");

  constexpr explicit FlexFrameTime(int64_t frameIndex) :
    m_frameIndex(frameIndex) {}

  // The frame that is on air at `unixMs`.
  static FlexFrameTime containing(int64_t unixMs);
  // The first frame whose start is at or after `unixMs`.
  static FlexFrameTime firstStartingAtOrAfter(int64_t unixMs);

  int64_t frameIndex() const { return m_frameIndex; }
  int64_t startUnixMs() const { return m_frameIndex * kFrameDurationMs; }
  // UTC calendar date of the frame, as days since 1970-01-01 (frames never straddle midnight).
  int64_t unixDay() const { return floorDivide(startUnixMs(), kMillisecondsPerDay); }

  // FLEX cycle within the hour, 0-14.
  uint32_t cycle() const { return static_cast<uint32_t>(frameOfHour() / kFramesPerCycle); }
  // FLEX frame within the cycle, 0-127.
  uint32_t frame() const { return static_cast<uint32_t>(frameOfHour() % kFramesPerCycle); }
  // Minute of the hour in which this frame starts (what the Flurry derives from cycle/frame).
  uint32_t minuteOfHour() const { return cycle() * 4 + frame() / kFramesPerMinute; }
  bool isFirstFrameOfMinute() const { return frame() % kFramesPerMinute == 0; }

  FlexFrameTime advancedBy(int64_t frameCount) const { return FlexFrameTime(m_frameIndex + frameCount); }
  FlexFrameTime next() const { return advancedBy(1); }

  bool operator==(const FlexFrameTime& other) const { return m_frameIndex == other.m_frameIndex; }
  bool operator!=(const FlexFrameTime& other) const { return m_frameIndex != other.m_frameIndex; }

private:
  int64_t frameOfHour() const;

  int64_t m_frameIndex;
};
