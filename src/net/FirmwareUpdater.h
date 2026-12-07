#pragma once

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_err.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

class FlexTransmitter;

// Writes a firmware image (the build's firmware.bin) into the inactive OTA slot and switches to it,
// for over-the-air updates through the web server.
//
// - The image's header and app description are checked before anything is erased: an ESP32 app
//   image for this chip and this project. That rejects bootloader.bin, partitions.bin, merged
//   images, and other projects' firmware.
// - The FLEX transmitter is suspended on a frame boundary before the flash is written: the Flurry
//   can crash when a frame is cut off, and flash erases delay the transmitter's frame-done
//   interrupt. It stays suspended until the restart, or resumes if the update fails.
// - finish() verifies the whole image (checksum and the SHA-256 hash appended to every image) before
//   making it the boot image, which catches corruption in transit.
// - With app rollback (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE), the new image boots "pending
//   verify". The application calls confirmRunningImage() once it has shown it works; if it resets
//   before that, the bootloader goes back to the previous image.
//
// One update at a time; begin(), write(), finish() and abort() are called from one task (the web
// server's). status() is safe from any task.
class FirmwareUpdater {
public:
  enum class Outcome {
    kOK,
    kInvalidImage, // the client sent something unusable (wrong file, wrong size, corrupt)
    kBusy, // another update is running, or the running image isn't confirmed yet
    kInternalError, // flash or transmitter failure
  };

  struct Status {
    std::string projectName; // an update must have the same
    std::string version; // of the running image
    std::string buildTime; // "Dec  7 2026 00:08:57"
    std::string partition; // running slot, "ota_0" or "ota_1"
    bool isPendingVerify = false; // running a new image that hasn't confirmed itself yet
    bool isUpdating = false;
    size_t maxImageBytes = 0; // size of the slot an update goes to
  };

  explicit FirmwareUpdater(FlexTransmitter*);

  Status status() const;

  // Starts an update with an image of `imageBytes` bytes.
  Outcome begin(size_t imageBytes, std::string& outMessage);
  // Appends the next part of the image.
  Outcome write(const uint8_t* data, size_t size, std::string& outMessage);
  // Verifies the complete image and makes it the boot image. Call scheduleRestart() next.
  Outcome finish(std::string& outMessage);
  // Abandons the update in progress (if any) and resumes the transmitter.
  void abort();
  // Restarts the device after `delayMs`, giving the web server time to send its response.
  void scheduleRestart(uint32_t delayMs);

  // Whether the running image is new and not confirmed yet (always false without app rollback).
  static bool isRunningImagePendingVerify();
  // Marks the running image as working, cancelling the rollback.
  static void confirmRunningImage();
  // Logs the running image's version, slot, and rollback state.
  static void logRunningImage();

private:
  static constexpr size_t kHeaderBytes = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);

  Outcome checkHeader(std::string& outMessage) const;
  Outcome startWriting(std::string& outMessage);
  Outcome fail(Outcome, std::string& outMessage, const std::string& message);

  static void restartNow(void*);

  FlexTransmitter* m_transmitter;
  std::atomic<bool> m_isUpdating{false};
  const esp_partition_t* m_partition = nullptr;
  esp_ota_handle_t m_handle = 0;
  bool m_hasBegunWriting = false; // esp_ota_begin() succeeded
  bool m_isTransmitterSuspended = false;
  size_t m_imageBytes = 0;
  size_t m_receivedBytes = 0;
  std::array<uint8_t, kHeaderBytes> m_header{};
  esp_timer_handle_t m_restartTimer = nullptr;
};
