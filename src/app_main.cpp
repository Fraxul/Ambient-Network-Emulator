#include "SelfTest.h"
#include "ambient/BroadcastScheduler.h"
#include "ambient/SyntheticWeather.h"
#include "ambient/TimeSyncSource.h"
#include "ambient/WeatherBroadcastSource.h"
#include "ambient/WeatherTable.h"
#include "flex/FlexTransmitter.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cinttypes>
#include <cstdio>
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

// Bit-rate trim (ppm, > 0 = faster) matching this unit's PIC crystal; found by sweeping with the
// console keys below while long weather frames are on air (docs/FLEX_generator_spec.md, bit-clock
// accuracy).
constexpr int32_t kBitRateTrimPPM = 0;

// Console keys for the sweep: '+'/'-' step the trim by 10 ppm, ']'/'[' by 50 ppm, '0' resets it
// to kBitRateTrimPPM, '?' prints it.
constexpr int32_t kTrimSmallStepPPM = 10;
constexpr int32_t kTrimLargeStepPPM = 50;
constexpr uint32_t kConsolePollMs = 100;
constexpr uint32_t kConsoleTaskStackBytes = 3072;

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

void runConsole(void*) {
  // Unbuffered; the console VFS stdin returns EOF when no key is waiting (if it blocks instead,
  // the task simply waits for the next key).
  std::setvbuf(stdin, nullptr, _IONBF, 0);
  while (true) {
    const int32_t key = std::getchar();
    if (key == EOF) {
      std::clearerr(stdin);
      vTaskDelay(pdMS_TO_TICKS(kConsolePollMs));
      continue;
    }
    const int32_t trimPPM = s_transmitter.bitRateTrimPPM();
    switch (key) {
      case '+':
      case '=':
        s_transmitter.setBitRateTrimPPM(trimPPM + kTrimSmallStepPPM);
        break;
      case '-':
        s_transmitter.setBitRateTrimPPM(trimPPM - kTrimSmallStepPPM);
        break;
      case ']':
        s_transmitter.setBitRateTrimPPM(trimPPM + kTrimLargeStepPPM);
        break;
      case '[':
        s_transmitter.setBitRateTrimPPM(trimPPM - kTrimLargeStepPPM);
        break;
      case '0':
        s_transmitter.setBitRateTrimPPM(kBitRateTrimPPM);
        break;
      case '?':
        ESP_LOGI(kTag, "bit-rate trim %+" PRId32 " ppm", trimPPM);
        break;
      default:
        break;
    }
  }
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

  // Until weather comes from a weather service, broadcast the synthetic test pattern with
  // forecasts starting today (US Eastern).
  SyntheticWeather::fillTestPattern(s_weatherTable, SyntheticWeather::localUnixDay(kBootUnixTime, SyntheticWeather::kTestPatternUTCOffsetHours));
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
  config.bitRateTrimPPM = kBitRateTrimPPM;
  ESP_ERROR_CHECK(s_transmitter.start(config, &s_broadcastScheduler));

  xTaskCreate(runConsole, "Console", kConsoleTaskStackBytes, nullptr, tskIDLE_PRIORITY + 1, nullptr);
  ESP_LOGI(kTag, "console: '+'/'-' trim +-%" PRId32 " ppm, ']'/'[' +-%" PRId32 " ppm, '0' reset, '?' show", kTrimSmallStepPPM, kTrimLargeStepPPM);
}
