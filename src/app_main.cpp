#include "SelfTest.h"
#include "ambient/BroadcastScheduler.h"
#include "ambient/SyntheticWeather.h"
#include "ambient/TimeSyncSource.h"
#include "ambient/WeatherBroadcastSource.h"
#include "ambient/WeatherTable.h"
#include "flex/FlexTransmitter.h"

#include "driver/gpio.h"
#include "esp_log.h"

#include <sys/time.h>

namespace {

constexpr const char* kTag = "Main";

// Radio-module interface (see CLAUDE.md, "Electrical interface").
constexpr gpio_num_t kAlarmOutPin = GPIO_NUM_18; // held low: high reports "radio VBAT low"
constexpr gpio_num_t kFSKOut1Pin = GPIO_NUM_19;
constexpr gpio_num_t kFSKOut2Pin = GPIO_NUM_20;
// Debug outputs.
constexpr gpio_num_t kFrameStrobePin = GPIO_NUM_15; // LED; toggles at every frame boundary
constexpr gpio_num_t kSampleClockPin = GPIO_NUM_14; // PARLIO sample clock, 12.8 kHz

// Until NTP is added, the clock starts at a fixed time: 2026-12-05 18:00:00 UTC.
constexpr time_t kBootUnixTime = 1796493600;

TimeSyncSource s_timeSyncSource;
WeatherTable s_weatherTable;
WeatherBroadcastSource s_weatherSource(&s_weatherTable);
BroadcastScheduler s_broadcastScheduler;
FlexTransmitter s_transmitter;

void configureAlarmOut() {
  const gpio_config_t alarmConfig = {
    .pin_bit_mask = 1ull << kAlarmOutPin,
    .mode = GPIO_MODE_OUTPUT,
    .pull_up_en = GPIO_PULLUP_DISABLE,
    .pull_down_en = GPIO_PULLDOWN_DISABLE,
    .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&alarmConfig));
  gpio_set_level(kAlarmOutPin, 0);
}

void setBootTime() {
  const timeval bootTime = {.tv_sec = kBootUnixTime, .tv_usec = 0};
  settimeofday(&bootTime, nullptr);
  ESP_LOGI(kTag, "system clock set to 2026-12-05 18:00:00 UTC");
}

} // namespace

extern "C" void app_main(void) {
  configureAlarmOut();
  setBootTime();

  if (!runSelfTest()) {
    ESP_LOGE(kTag, "self-test failed; not transmitting");
    return;
  }

  // Until weather comes from a weather service, broadcast a synthetic test pattern with forecasts
  // starting today (US Eastern).
  SyntheticWeather::fillTestPattern(s_weatherTable, SyntheticWeather::TestPattern::kPollenExperiment, SyntheticWeather::localUnixDay(kBootUnixTime, SyntheticWeather::kTestPatternUTCOffsetHours));
  ESP_LOGI(kTag, "weather table filled with the synthetic test pattern (%u records per pass)", static_cast<unsigned>(s_weatherSource.recordsPerPass()));

  s_timeSyncSource.setDaylightSavingTime(false);
  s_broadcastScheduler.addRecordSource(&s_timeSyncSource);
  s_broadcastScheduler.addRecordSource(&s_weatherSource);

  FlexTransmitter::Config config;
  config.fskOut1Pin = kFSKOut1Pin;
  config.fskOut2Pin = kFSKOut2Pin;
  config.clockOutPin = kSampleClockPin;
  config.frameStrobePin = kFrameStrobePin;
  config.shouldInvertFSKOut1 = true;
  ESP_ERROR_CHECK(s_transmitter.start(config, &s_broadcastScheduler));
}
