#include "flex/FlexTransmitter.h"

#include "flex/FlexSampleEncoder.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <sys/time.h>

namespace {

constexpr const char* kTag = "FlexTX";

// Frame length adjustment step: the sample encoder's bit-sync extension, 2 FLEX bits. The C6's
// PARLIO counts transaction length in bytes and the driver warns about lengths that are not a
// multiple of 32 bits; 2 FLEX bits = 16 samples = 32 bits. The step must be an even number of bits
// to keep the 1010 bit-sync pattern in phase. A normal frame is sent from the end of the
// extension, a lengthened one includes it, and a shortened one also skips the frame's first
// kAdjustStepBits (of its 32-bit bit sync); see FlexSampleEncoder.h.
constexpr uint32_t kAdjustStepBits = FlexSampleEncoder::kExtensionBits;
constexpr size_t kAdjustStepBytes = FlexSampleEncoder::kExtensionBytes;
constexpr int64_t kAdjustStepUs = int64_t{kAdjustStepBits} * 1000000 / FlexSampleEncoder::kBitRateHz;
constexpr size_t kBufferBytes = FlexSampleEncoder::kBufferBytes;

constexpr int64_t kStartLeadTimeUs = 500000; // time to build the first frames before air time
constexpr int64_t kBusyWaitUs = 20000; // final approach to the start time is a busy wait
constexpr int64_t kRealignThresholdUs = 50000;
constexpr uint32_t kDoneTimeoutMs = 2 * FlexFrameTime::kFrameDurationMs + 500;
constexpr uint32_t kTaskStackBytes = 6144;
constexpr UBaseType_t kTaskPriority = configMAX_PRIORITIES - 2;

int64_t currentUnixMicroseconds() {
  timeval now;
  gettimeofday(&now, nullptr);
  return int64_t{now.tv_sec} * 1000000 + now.tv_usec;
}

// esp_timer_get_time() - Unix time, in microseconds. Both clocks run from the same crystal, so
// this holds until the system time is stepped (an NTP sync).
int64_t measureTimerMinusUnixUs() {
  const int64_t timerBeforeUs = esp_timer_get_time();
  const int64_t unixNowUs = currentUnixMicroseconds();
  const int64_t timerAfterUs = esp_timer_get_time();
  return (timerBeforeUs + timerAfterUs) / 2 - unixNowUs;
}

} // namespace

esp_err_t FlexTransmitter::start(const Config& config, IFrameSource* frameSource) {
  ESP_RETURN_ON_FALSE(frameSource && !m_task, ESP_ERR_INVALID_STATE, kTag, "already started or no frame source");
  m_config = config;
  m_frameSource = frameSource;
  setBitRateTrimPPM(config.bitRateTrimPPM);
  ESP_RETURN_ON_ERROR(configureHardware(), kTag, "hardware setup failed");
  ESP_RETURN_ON_FALSE(xTaskCreate(taskEntry, "FlexTX", kTaskStackBytes, this, kTaskPriority, &m_task) == pdPASS, ESP_ERR_NO_MEM, kTag, "task creation failed");
  return ESP_OK;
}

esp_err_t FlexTransmitter::configureHardware() {
  if (m_config.frameStrobePin != GPIO_NUM_NC) {
    const gpio_config_t strobeConfig = {
      .pin_bit_mask = 1ull << m_config.frameStrobePin,
      .mode = GPIO_MODE_OUTPUT,
      .pull_up_en = GPIO_PULLUP_DISABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&strobeConfig), kTag, "strobe GPIO");
    gpio_set_level(m_config.frameStrobePin, 0);
  }

  for (uint8_t*& buffer : m_buffers) {
    buffer = static_cast<uint8_t*>(heap_caps_aligned_calloc(4, 1, kBufferBytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    ESP_RETURN_ON_FALSE(buffer, ESP_ERR_NO_MEM, kTag, "frame buffer allocation failed");
  }

  m_doneQueue = xQueueCreate(kBufferCount, sizeof(int64_t));
  ESP_RETURN_ON_FALSE(m_doneQueue, ESP_ERR_NO_MEM, kTag, "queue creation failed");

  parlio_tx_unit_config_t unitConfig = {};
  unitConfig.clk_src = PARLIO_CLK_SRC_XTAL;
  unitConfig.clk_in_gpio_num = GPIO_NUM_NC;
  unitConfig.output_clk_freq_hz = FlexSampleEncoder::kSampleRateHz;
  unitConfig.data_width = FlexSampleEncoder::kDataWidth;
  for (gpio_num_t& pin : unitConfig.data_gpio_nums)
    pin = GPIO_NUM_NC;
  unitConfig.data_gpio_nums[0] = m_config.fskOut1Pin;
  unitConfig.data_gpio_nums[1] = m_config.fskOut2Pin;
  unitConfig.clk_out_gpio_num = m_config.clockOutPin;
  unitConfig.valid_gpio_num = GPIO_NUM_NC;
  unitConfig.trans_queue_depth = kBufferCount;
  unitConfig.max_transfer_size = kBufferBytes;
  unitConfig.shift_edge = PARLIO_SHIFT_EDGE_NEG; // data changes on the falling edge of the debug clock
  unitConfig.bit_pack_order = PARLIO_BIT_PACK_ORDER_LSB;
  ESP_RETURN_ON_ERROR(parlio_new_tx_unit(&unitConfig, &m_unit), kTag, "PARLIO TX unit creation failed");

  const parlio_tx_event_callbacks_t callbacks = {
    .on_trans_done = onTransmitDone,
    .on_buffer_switched = nullptr,
  };
  ESP_RETURN_ON_ERROR(parlio_tx_unit_register_event_callbacks(m_unit, &callbacks, this), kTag, "callback registration failed");
  ESP_RETURN_ON_ERROR(parlio_tx_unit_enable(m_unit), kTag, "PARLIO TX enable failed");

  ESP_LOGI(kTag, "PARLIO TX: %" PRIu32 " Hz sample clock, %" PRIu32 " samples/bit, FSKO1=GPIO%d FSKO2=GPIO%d clock=GPIO%d strobe=GPIO%d%s",
    FlexSampleEncoder::kSampleRateHz, FlexSampleEncoder::kSamplesPerBit, m_config.fskOut1Pin, m_config.fskOut2Pin, m_config.clockOutPin, m_config.frameStrobePin,
    m_config.shouldInvertFSKOut1 ? ", FSKO1 inverted" : "");
  return ESP_OK;
}

void FlexTransmitter::setBitRateTrimPPM(int32_t bitRateTrimPPM) {
  const int32_t clampedPPM = std::clamp(bitRateTrimPPM, -FlexSampleEncoder::kMaxBitRateTrimPPM, FlexSampleEncoder::kMaxBitRateTrimPPM);
  m_bitRateTrimPPM.store(clampedPPM);
  ESP_LOGI(kTag, "bit-rate trim %+" PRId32 " ppm (frames already built keep the old trim)", clampedPPM);
}

void FlexTransmitter::taskEntry(void* transmitter) {
  static_cast<FlexTransmitter*>(transmitter)->run();
}

bool FlexTransmitter::suspend(uint32_t timeoutMs) {
  std::unique_lock<std::mutex> lock(m_suspendMutex);
  m_isSuspendRequested.store(true);
  const bool isIdle = m_suspendCondition.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return m_isIdle; });
  if (isIdle)
    ESP_LOGI(kTag, "suspended");
  return isIdle;
}

void FlexTransmitter::resume() {
  {
    const std::lock_guard<std::mutex> lock(m_suspendMutex);
    m_isSuspendRequested.store(false);
  }
  m_suspendCondition.notify_all();
  ESP_LOGI(kTag, "resumed");
}

void FlexTransmitter::run() {
  while (true) {
    waitWhileSuspended();
    if (!startStream())
      continue;
    streamUntilRealignmentNeeded();
    stopStream();
  }
}

void FlexTransmitter::waitWhileSuspended() {
  std::unique_lock<std::mutex> lock(m_suspendMutex);
  m_isIdle = true;
  m_suspendCondition.notify_all();
  m_suspendCondition.wait(lock, [this] { return !m_isSuspendRequested.load(); });
  m_isIdle = false;
}

bool FlexTransmitter::startStream() {
  // Relate the esp_timer clock (which times the transmission) to the system's UTC clock.
  m_timerMinusUnixUs = measureTimerMinusUnixUs();
  const int64_t unixNowUs = esp_timer_get_time() - m_timerMinusUnixUs;

  const FlexFrameTime firstFrame = FlexFrameTime::firstStartingAtOrAfter((unixNowUs + kStartLeadTimeUs + 999) / 1000);
  m_nextFrameTime = firstFrame;
  for (size_t i = 0; i < kBufferCount; ++i) {
    prepareFrame(i, m_nextFrameTime);
    m_nextFrameTime = m_nextFrameTime.next();
  }

  const int64_t startTimerUs = frameStartTimerUs(firstFrame);
  const int64_t sleepUs = startTimerUs - esp_timer_get_time() - kBusyWaitUs;
  if (sleepUs > 0)
    vTaskDelay(pdMS_TO_TICKS(sleepUs / 1000));
  if (m_isSuspendRequested.load()) {
    ESP_LOGI(kTag, "stream start cancelled for suspend");
    return false;
  }
  while (esp_timer_get_time() < startTimerUs) {
  }

  toggleFrameStrobe();
  FlexFrameTime frameTime = firstFrame;
  for (size_t i = 0; i < kBufferCount; ++i) {
    queueFrame(i, frameTime, LengthAdjustment::kNormal);
    frameTime = frameTime.next();
  }
  m_nextBufferIndex = 0;
  m_driftStatistics = DriftStatistics{};

  ESP_LOGI(kTag, "stream started at cycle %" PRIu32 " frame %" PRIu32 " (start latency %" PRId64 " us)",
    firstFrame.cycle(), firstFrame.frame(), esp_timer_get_time() - startTimerUs);
  return true;
}

void FlexTransmitter::streamUntilRealignmentNeeded() {
  while (true) {
    int64_t doneTimerUs = 0;
    if (xQueueReceive(m_doneQueue, &doneTimerUs, pdMS_TO_TICKS(kDoneTimeoutMs)) != pdTRUE) {
      ESP_LOGE(kTag, "frame completion timed out; realigning");
      return;
    }

    const InFlightFrame completed = m_inFlightFrames[m_inFlightHead];
    m_inFlightHead = (m_inFlightHead + 1) % kBufferCount;
    --m_inFlightCount;

    // Queue nothing more; stopStream() waits for the frames still in flight.
    if (m_isSuspendRequested.load()) {
      ESP_LOGI(kTag, "suspending after the %u frames in flight", static_cast<unsigned>(m_inFlightCount));
      return;
    }

    // Follow changes to the system time. A step (an NTP sync) moves the whole UTC grid: restart
    // on it. A small correction shows up as drift below and is absorbed by length adjustments.
    const int64_t timerMinusUnixUs = measureTimerMinusUnixUs();
    const int64_t clockStepUs = m_timerMinusUnixUs - timerMinusUnixUs; // > 0: the clock moved forward
    if (clockStepUs > kRealignThresholdUs || clockStepUs < -kRealignThresholdUs) {
      ESP_LOGI(kTag, "system clock stepped by %+" PRId64 " ms; realigning", clockStepUs / 1000);
      return;
    }
    m_timerMinusUnixUs = timerMinusUnixUs;

    // Drift of the completed frame's end against the UTC grid (positive = late), and the drift
    // predicted once the frames still in flight have been sent with their adjustments.
    const int64_t driftUs = doneTimerUs - frameStartTimerUs(completed.frameTime.next());
    if (driftUs > kRealignThresholdUs || driftUs < -kRealignThresholdUs) {
      ESP_LOGE(kTag, "drift %" PRId64 " us at cycle %" PRIu32 " frame %" PRIu32 "; realigning", driftUs, completed.frameTime.cycle(), completed.frameTime.frame());
      return;
    }
    int64_t predictedUs = driftUs;
    for (size_t i = 0; i < m_inFlightCount; ++i)
      predictedUs += m_inFlightFrames[(m_inFlightHead + i) % kBufferCount].lengthAdjustmentUs;

    LengthAdjustment adjustment = LengthAdjustment::kNormal;
    if (predictedUs > kAdjustStepUs)
      adjustment = LengthAdjustment::kShorten;
    else if (predictedUs < -kAdjustStepUs)
      adjustment = LengthAdjustment::kLengthen;
    recordDrift(driftUs, adjustment, completed.frameTime);

    const size_t bufferIndex = m_nextBufferIndex;
    m_nextBufferIndex = (m_nextBufferIndex + 1) % kBufferCount;
    prepareFrame(bufferIndex, m_nextFrameTime);
    queueFrame(bufferIndex, m_nextFrameTime, adjustment);
    m_nextFrameTime = m_nextFrameTime.next();
  }
}

void FlexTransmitter::stopStream() {
  if (parlio_tx_unit_wait_all_done(m_unit, 3 * FlexFrameTime::kFrameDurationMs) != ESP_OK)
    ESP_LOGE(kTag, "pending frames did not complete");
  xQueueReset(m_doneQueue);
  m_inFlightHead = 0;
  m_inFlightCount = 0;
}

void FlexTransmitter::prepareFrame(size_t bufferIndex, const FlexFrameTime& frameTime) {
  m_frameSource->getFrameBits(frameTime, m_frameBits);
  FlexSampleEncoder::encodeFrame(m_frameBits, m_bitRateTrimPPM.load(), m_config.shouldInvertFSKOut1, m_buffers[bufferIndex]);
}

void FlexTransmitter::queueFrame(size_t bufferIndex, const FlexFrameTime& frameTime, LengthAdjustment adjustment) {
  size_t offsetBytes = kAdjustStepBytes;
  int64_t lengthAdjustmentUs = 0;
  if (adjustment == LengthAdjustment::kShorten) {
    offsetBytes = 2 * kAdjustStepBytes;
    lengthAdjustmentUs = -kAdjustStepUs;
  } else if (adjustment == LengthAdjustment::kLengthen) {
    offsetBytes = 0;
    lengthAdjustmentUs = kAdjustStepUs;
  }

  InFlightFrame& slot = m_inFlightFrames[(m_inFlightHead + m_inFlightCount) % kBufferCount];
  slot.frameTime = frameTime;
  slot.lengthAdjustmentUs = lengthAdjustmentUs;
  ++m_inFlightCount;

  parlio_transmit_config_t transmitConfig = {};
  // Idle level between frames = the level of the bit sync's first bit (D = 1).
  transmitConfig.idle_value = m_config.shouldInvertFSKOut1 ? 0 : 1;
  const esp_err_t result = parlio_tx_unit_transmit(m_unit, m_buffers[bufferIndex] + offsetBytes, (kBufferBytes - offsetBytes) * 8, &transmitConfig);
  if (result != ESP_OK)
    ESP_LOGE(kTag, "transmit failed: %s", esp_err_to_name(result)); // the completion timeout will trigger a realignment
}

void FlexTransmitter::toggleFrameStrobe() {
  if (m_config.frameStrobePin == GPIO_NUM_NC)
    return;
  m_frameStrobeLevel ^= 1;
  gpio_set_level(m_config.frameStrobePin, m_frameStrobeLevel);
}

bool FlexTransmitter::onTransmitDone(parlio_tx_unit_handle_t, const parlio_tx_done_event_data_t*, void* transmitter) {
  // Runs in the PARLIO ISR before the driver starts the next queued frame: keep it short.
  FlexTransmitter* self = static_cast<FlexTransmitter*>(transmitter);
  const int64_t nowUs = esp_timer_get_time();
  self->toggleFrameStrobe();
  BaseType_t hasWokenTask = pdFALSE;
  xQueueSendFromISR(self->m_doneQueue, &nowUs, &hasWokenTask);
  return hasWokenTask == pdTRUE;
}

void FlexTransmitter::recordDrift(int64_t driftUs, LengthAdjustment adjustment, const FlexFrameTime& completedFrame) {
  DriftStatistics& statistics = m_driftStatistics;
  if (statistics.frameCount == 0 || driftUs < statistics.minimumUs)
    statistics.minimumUs = driftUs;
  if (statistics.frameCount == 0 || driftUs > statistics.maximumUs)
    statistics.maximumUs = driftUs;
  ++statistics.frameCount;
  if (adjustment == LengthAdjustment::kShorten)
    ++statistics.shortenedCount;
  else if (adjustment == LengthAdjustment::kLengthen)
    ++statistics.lengthenedCount;

  ESP_LOGD(kTag, "cycle %" PRIu32 " frame %" PRIu32 " done, drift %" PRId64 " us", completedFrame.cycle(), completedFrame.frame(), driftUs);
  if (completedFrame.next().isFirstFrameOfMinute()) {
    ESP_LOGI(kTag, "last %" PRIu32 " frames: drift %" PRId64 "..%" PRId64 " us, %" PRIu32 " shortened, %" PRIu32 " lengthened, trim %+" PRId32 " ppm",
      statistics.frameCount, statistics.minimumUs, statistics.maximumUs, statistics.shortenedCount, statistics.lengthenedCount, m_bitRateTrimPPM.load());
    statistics = DriftStatistics{};
  }
}
