#include "SelfTest.h"
#include "ambient/BroadcastScheduler.h"
#include "ambient/SyntheticWeather.h"
#include "ambient/TimeSyncSource.h"
#include "ambient/WeatherBroadcastSource.h"
#include "ambient/WeatherTable.h"
#include "flex/FlexTransmitter.h"
#include "net/CaptiveDNSServer.h"
#include "net/FirmwareUpdater.h"
#include "net/NTPClient.h"
#include "net/SettingsStore.h"
#include "net/WeatherClient.h"
#include "net/WebServer.h"
#include "net/WiFiManager.h"

#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cinttypes>
#include <cstdio>
#include <ctime>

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
constexpr int32_t kBitRateTrimPPM = 100;

// Console keys for the sweep: '+'/'-' step the trim by 10 ppm, ']'/'[' by 50 ppm, '0' resets it
// to kBitRateTrimPPM, '?' prints it.
constexpr int32_t kTrimSmallStepPPM = 10;
constexpr int32_t kTrimLargeStepPPM = 50;
constexpr uint32_t kConsolePollMs = 100;
constexpr uint32_t kConsoleTaskStackBytes = 3072;
constexpr uint32_t kUSBSerialJTAGBufferBytes = 256;

// While waiting for the first NTP sync, how often to log that it hasn't happened yet.
constexpr uint32_t kTimeSyncReminderMs = 30000;

// A new firmware image confirms itself (cancelling the rollback) once the station has an IP address
// and the web server is running, so it can be updated again. Checked this often.
constexpr uint32_t kFirmwareConfirmPollMs = 1000;
constexpr uint32_t kFirmwareConfirmTaskStackBytes = 3072;

// Broadcast the synthetic test pattern (SyntheticWeather) instead of weather from the National
// Weather Service, for testing the display.
constexpr bool kShouldBroadcastTestPattern = false;

TimeSyncSource s_timeSyncSource;
WeatherTable s_weatherTable;
WeatherBroadcastSource s_weatherSource(&s_weatherTable);
BroadcastScheduler s_broadcastScheduler;
FlexTransmitter s_transmitter;
SettingsStore s_settingsStore;
WiFiManager s_wifiManager(&s_settingsStore);
NTPClient s_ntpClient(&s_settingsStore);
WeatherClient s_weatherClient(&s_settingsStore, &s_weatherTable, &s_timeSyncSource);
FirmwareUpdater s_firmwareUpdater(&s_transmitter);
WebServer s_webServer(&s_settingsStore, &s_wifiManager, &s_ntpClient, &s_weatherClient, &s_firmwareUpdater);
CaptiveDNSServer s_captiveDNSServer;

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

// Keys can arrive on either console port. stdin is the primary console, UART0 (the USB-to-UART
// bridge); its VFS read returns EOF when no key is waiting. The native USB port
// (USB-Serial-JTAG) is the secondary console, which ESP-IDF only writes to. Unless something
// drains its receive FIFO, the host's writes stall (the terminal hangs), so it is read through
// its driver.
void startConsoleInput() {
  std::setvbuf(stdin, nullptr, _IONBF, 0);
#if CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
  usb_serial_jtag_driver_config_t usbConfig = {};
  usbConfig.tx_buffer_size = kUSBSerialJTAGBufferBytes;
  usbConfig.rx_buffer_size = kUSBSerialJTAGBufferBytes;
  if (usb_serial_jtag_driver_install(&usbConfig) == ESP_OK) {
    // Console output to this port must now go through the driver as well. Its writes drop
    // characters rather than block when no host is reading.
    usb_serial_jtag_vfs_use_driver();
  } else {
    ESP_LOGW(kTag, "USB-Serial-JTAG driver install failed; console keys work on UART0 only");
  }
#endif
}

// The next key from either console port, or EOF.
int32_t readConsoleKey() {
#if CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
  uint8_t byte = 0;
  if (usb_serial_jtag_is_driver_installed() && usb_serial_jtag_read_bytes(&byte, 1, 0) == 1)
    return byte;
#endif
  const int32_t key = std::getchar();
  if (key == EOF)
    std::clearerr(stdin);
  return key;
}

void runConsole(void*) {
  startConsoleInput();
  while (true) {
    const int32_t key = readConsoleKey();
    if (key == EOF) {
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
        // Just print the bit-rate trim.
        break;
      default:
        continue;
    }
    ESP_LOGI(kTag, "bit-rate trim %+" PRId32 " ppm", s_transmitter.bitRateTrimPPM());
  }
}

void confirmFirmwareWhenOnline(void*) {
  while (s_wifiManager.status().stationState != WiFiManager::StationState::kConnected)
    vTaskDelay(pdMS_TO_TICKS(kFirmwareConfirmPollMs));
  FirmwareUpdater::confirmRunningImage();
  vTaskDelete(nullptr);
}

// Settings, Wi-Fi (client network and setup portal), NTP, and the configuration web server.
// Failures are logged. Returns whether the NTP client is running: without it the clock is never
// set, so nothing can be transmitted.
bool startNetworking() {
  if (s_settingsStore.load() != ESP_OK)
    ESP_LOGE(kTag, "loading settings failed; using defaults");
  if (s_wifiManager.start() != ESP_OK) {
    ESP_LOGE(kTag, "Wi-Fi start failed; no network");
    return false;
  }
  const bool isNTPRunning = s_ntpClient.start() == ESP_OK;
  if (!isNTPRunning)
    ESP_LOGE(kTag, "NTP client start failed");
  if (s_captiveDNSServer.start(s_wifiManager.portalAddress()) != ESP_OK)
    ESP_LOGE(kTag, "captive-portal DNS server start failed");
  if (s_webServer.start() != ESP_OK)
    ESP_LOGE(kTag, "web server start failed"); // a new firmware image is not confirmed: it rolls back on the next reset
  else if (FirmwareUpdater::isRunningImagePendingVerify())
    xTaskCreate(confirmFirmwareWhenOnline, "FirmwareConfirm", kFirmwareConfirmTaskStackBytes, nullptr, tskIDLE_PRIORITY + 1, nullptr);
  return isNTPRunning;
}

// The RTC isn't battery-backed, and the Flurry ignores everything before the first time record, so
// the broadcast waits for the clock to be set. Meanwhile the clock's signal meter reads zero.
void waitForTimeSync() {
  ESP_LOGI(kTag, "waiting for the first NTP sync before transmitting");
  while (!s_ntpClient.waitForFirstSync(pdMS_TO_TICKS(kTimeSyncReminderMs)))
    ESP_LOGW(kTag, "still waiting for the time from %s", s_ntpClient.status().server.c_str());
}

// Fills the weather table, then starts transmitting. Until the first forecast arrives the table is
// empty, and the clock shows "IN NETWORK-PLS WAIT 1 HR".
void startBroadcast() {
  if (kShouldBroadcastTestPattern) {
    // Forecasts starting today (US Eastern).
    const int64_t today = SyntheticWeather::localUnixDay(std::time(nullptr), SyntheticWeather::kTestPatternUTCOffsetHours);
    SyntheticWeather::fillTestPattern(s_weatherTable, today);
    ESP_LOGI(kTag, "weather table filled with the synthetic test pattern");
  } else if (s_weatherClient.start() != ESP_OK) {
    ESP_LOGE(kTag, "weather client start failed; no weather");
  }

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
}

} // namespace

extern "C" void app_main(void) {
  configureAlarmOut();
  FirmwareUpdater::logRunningImage();

  if (!runSelfTest()) {
    ESP_LOGE(kTag, "self-test failed; not transmitting");
    return;
  }

  const bool isNTPRunning = startNetworking();

  xTaskCreate(runConsole, "Console", kConsoleTaskStackBytes, nullptr, tskIDLE_PRIORITY + 1, nullptr);
  ESP_LOGI(kTag, "console: '+'/'-' trim +-%" PRId32 " ppm, ']'/'[' +-%" PRId32 " ppm, '0' reset, '?' show", kTrimSmallStepPPM, kTrimLargeStepPPM);

  if (!isNTPRunning) {
    ESP_LOGE(kTag, "the clock can't be set; not transmitting");
    return;
  }
  waitForTimeSync();
  startBroadcast();
}
