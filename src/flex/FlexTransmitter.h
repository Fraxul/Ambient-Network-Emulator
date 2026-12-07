#pragma once

#include "flex/FlexFrameBuilder.h"
#include "flex/FlexFrameTime.h"
#include "flex/IFrameSource.h"

#include "driver/gpio.h"
#include "driver/parlio_tx.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>

// Streams FLEX frames continuously on the radio-module FSK lines using the ESP32-C6's PARLIO TX
// unit, with frame starts aligned to the UTC frame grid (FlexFrameTime) of the system clock.
//
// - Sample clock: 40 MHz XTAL / 3125 = 12.8 kHz exactly, nominally 8 samples per 625 us FLEX bit.
//   Two data lines: bit 0 = FSK Out 1 (the bitstream), bit 1 = FSK Out 2 (held low in 2-level
//   FLEX). FlexSampleEncoder builds the sample buffers.
// - Bit-rate trim: shifts the bit rate within each frame by whole ppm to match the PIC's crystal,
//   which long frames need (docs/FLEX_generator_spec.md, bit-clock accuracy). Frame lengths and
//   timing do not change. It can be changed while streaming.
// - Each frame is one PARLIO transaction; three frame buffers rotate so the next frames are built
//   while the current one is on air. The C6 cannot chain transactions seamlessly: the driver
//   restarts the unit from its EOF interrupt, leaving a short gap at every frame boundary.
// - Those gaps accumulate into drift against the UTC grid. Each frame's end is timestamped, and
//   when the predicted drift exceeds one step (2 FLEX bits, 1.25 ms), a frame is sent 2 bits
//   shorter (or longer) by trimming (or extending) its leading bit-sync pattern.
// - The offset between esp_timer and the system clock is measured again after every frame. If the
//   system time was stepped by more than kRealignThresholdUs (an NTP sync), or the drift ever
//   exceeds it (stalled pipeline), the stream is stopped and restarted on the next frame boundary
//   of the new UTC grid. Smaller corrections are absorbed by the frame length adjustments.
// - suspend() stops the stream on a frame boundary, for a firmware update and the restart after it:
//   the Flurry can crash when a frame is cut off mid-transmission.
class FlexTransmitter {
public:
  struct Config {
    gpio_num_t fskOut1Pin = GPIO_NUM_NC; // FLEX bitstream
    gpio_num_t fskOut2Pin = GPIO_NUM_NC; // held low (2-level FLEX)
    gpio_num_t clockOutPin = GPIO_NUM_NC; // debug: PARLIO sample clock (12.8 kHz)
    gpio_num_t frameStrobePin = GPIO_NUM_NC; // debug: toggles at every frame boundary
    bool shouldInvertFSKOut1 = true; // the PIC decodes D = NOT(FSKO1)
    int32_t bitRateTrimPPM = 0; // > 0: faster bit rate; initial value for setBitRateTrimPPM()
  };

  FlexTransmitter() = default;
  FlexTransmitter(const FlexTransmitter&) = delete;
  FlexTransmitter& operator=(const FlexTransmitter&) = delete;

  // Configures the hardware and starts the transmitter task. `frameSource` must outlive the
  // transmitter; it is called from the transmitter task only.
  esp_err_t start(const Config&, IFrameSource* frameSource);

  // Bit-rate trim in ppm (> 0 = faster), clamped to +-FlexSampleEncoder::kMaxBitRateTrimPPM. Safe
  // to call from any task. Frames already built keep their trim, so a change reaches the air
  // after the kBufferCount frames in flight (about 5.6 s).
  int32_t bitRateTrimPPM() const { return m_bitRateTrimPPM.load(); }
  void setBitRateTrimPPM(int32_t);

  // Stops transmitting at the end of the frames already queued (a frame boundary) and waits for
  // that, up to `timeoutMs` (the queued frames take up to kBufferCount frame durations, about
  // 5.6 s). Returns whether the transmitter is idle. Safe to call from any task, also before
  // start(), in which case the stream doesn't begin until resume(). Calls don't nest.
  bool suspend(uint32_t timeoutMs);
  // Restarts the stream on the next frame boundary of the UTC grid.
  void resume();

private:
  static constexpr size_t kBufferCount = 3;

  enum class LengthAdjustment {
    kShorten,
    kNormal,
    kLengthen,
  };

  struct InFlightFrame {
    FlexFrameTime frameTime{0};
    int64_t lengthAdjustmentUs = 0;
  };

  struct DriftStatistics {
    int64_t minimumUs = 0;
    int64_t maximumUs = 0;
    uint32_t frameCount = 0;
    uint32_t shortenedCount = 0;
    uint32_t lengthenedCount = 0;
  };

  static void taskEntry(void* transmitter);
  static bool onTransmitDone(parlio_tx_unit_handle_t, const parlio_tx_done_event_data_t*, void* transmitter);

  esp_err_t configureHardware();
  void run();
  void waitWhileSuspended();
  // Returns false, with nothing queued, if a suspend was requested before the first frame.
  bool startStream();
  void streamUntilRealignmentNeeded();
  void stopStream();

  void prepareFrame(size_t bufferIndex, const FlexFrameTime&);
  void queueFrame(size_t bufferIndex, const FlexFrameTime&, LengthAdjustment);
  void toggleFrameStrobe();
  void recordDrift(int64_t driftUs, LengthAdjustment, const FlexFrameTime& completedFrame);

  int64_t frameStartTimerUs(const FlexFrameTime& frameTime) const { return frameTime.startUnixMs() * 1000 + m_timerMinusUnixUs; }

  Config m_config;
  IFrameSource* m_frameSource = nullptr;
  parlio_tx_unit_handle_t m_unit = nullptr;
  QueueHandle_t m_doneQueue = nullptr; // esp_timer timestamps of frame completions (from the ISR)
  TaskHandle_t m_task = nullptr;

  std::array<uint8_t*, kBufferCount> m_buffers{};
  size_t m_nextBufferIndex = 0;
  std::array<InFlightFrame, kBufferCount> m_inFlightFrames{}; // FIFO, in transmission order
  size_t m_inFlightHead = 0;
  size_t m_inFlightCount = 0;

  FlexFrameTime m_nextFrameTime{0};
  int64_t m_timerMinusUnixUs = 0; // esp_timer_get_time() - Unix time, in microseconds
  uint32_t m_frameStrobeLevel = 0;
  DriftStatistics m_driftStatistics;
  FlexFrameBuilder::FrameBits m_frameBits{};
  std::atomic<int32_t> m_bitRateTrimPPM{0};

  std::mutex m_suspendMutex; // guards m_isIdle and changes to m_isSuspendRequested
  std::condition_variable m_suspendCondition;
  std::atomic<bool> m_isSuspendRequested{false}; // also read by the stream loop without the mutex
  bool m_isIdle = true; // no frames in flight (also before start())
};
