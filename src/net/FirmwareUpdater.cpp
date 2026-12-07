#include "net/FirmwareUpdater.h"

#include "flex/FlexFrameTime.h"
#include "flex/FlexTransmitter.h"

#include "esp_log.h"
#include "esp_system.h"
#include "sdkconfig.h"

#include <algorithm>
#include <cstring>

namespace {

constexpr const char* kTag = "Firmware";

// The transmitter has up to three frames queued; give it a little more than that to go idle.
constexpr uint32_t kSuspendTimeoutMs = 4 * FlexFrameTime::kFrameDurationMs;

// esp_app_desc_t strings are fixed-size and not always NUL-terminated.
template <size_t size>
std::string fixedString(const char (&text)[size]) {
  return std::string(text, strnlen(text, size));
}

} // namespace

FirmwareUpdater::FirmwareUpdater(FlexTransmitter* flexTransmitter) :
  m_transmitter(flexTransmitter) {}

FirmwareUpdater::Status FirmwareUpdater::status() const {
  const esp_app_desc_t* description = esp_app_get_description();
  const esp_partition_t* running = esp_ota_get_running_partition();
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);

  Status status;
  status.projectName = fixedString(description->project_name);
  status.version = fixedString(description->version);
  status.buildTime = fixedString(description->date) + " " + fixedString(description->time);
  status.partition = running ? running->label : "";
  status.isPendingVerify = isRunningImagePendingVerify();
  status.isUpdating = m_isUpdating.load();
  status.maxImageBytes = next ? next->size : 0;
  return status;
}

FirmwareUpdater::Outcome FirmwareUpdater::begin(size_t imageBytes, std::string& outMessage) {
  if (m_isUpdating.exchange(true)) {
    outMessage = "Another update is in progress.";
    return Outcome::kBusy;
  }
  m_partition = esp_ota_get_next_update_partition(nullptr);
  m_handle = 0;
  m_hasBegunWriting = false;
  m_isTransmitterSuspended = false;
  m_imageBytes = imageBytes;
  m_receivedBytes = 0;

  if (!m_partition)
    return fail(Outcome::kInternalError, outMessage, "There is no OTA slot to write to.");
  if (isRunningImagePendingVerify())
    return fail(Outcome::kBusy, outMessage, "The running firmware is new and hasn't confirmed itself yet; it does so once it is on the network. Try again in a minute.");
  if (imageBytes < kHeaderBytes)
    return fail(Outcome::kInvalidImage, outMessage, "The file is too small to be a firmware image.");
  if (imageBytes > m_partition->size)
    return fail(Outcome::kInvalidImage, outMessage, "The file is larger than the " + std::to_string(m_partition->size / 1024) + " KB firmware slot.");

  ESP_LOGI(kTag, "receiving a %u-byte image for %s", static_cast<unsigned>(imageBytes), m_partition->label);
  return Outcome::kOK;
}

FirmwareUpdater::Outcome FirmwareUpdater::write(const uint8_t* data, size_t size, std::string& outMessage) {
  if (!m_isUpdating.load() || size > m_imageBytes - m_receivedBytes)
    return fail(Outcome::kInvalidImage, outMessage, "More data than announced.");

  // The header is collected first and checked before anything is erased.
  if (m_receivedBytes < kHeaderBytes) {
    const size_t headerPart = std::min(size, kHeaderBytes - m_receivedBytes);
    std::memcpy(m_header.data() + m_receivedBytes, data, headerPart);
    m_receivedBytes += headerPart;
    data += headerPart;
    size -= headerPart;
    if (m_receivedBytes < kHeaderBytes)
      return Outcome::kOK;
    const Outcome outcome = startWriting(outMessage);
    if (outcome != Outcome::kOK)
      return outcome;
  }

  if (size == 0)
    return Outcome::kOK;
  const esp_err_t result = esp_ota_write(m_handle, data, size);
  if (result != ESP_OK)
    return fail(Outcome::kInternalError, outMessage, std::string("Writing the flash failed: ") + esp_err_to_name(result));
  m_receivedBytes += size;
  return Outcome::kOK;
}

FirmwareUpdater::Outcome FirmwareUpdater::finish(std::string& outMessage) {
  if (!m_isUpdating.load() || !m_hasBegunWriting || m_receivedBytes != m_imageBytes)
    return fail(Outcome::kInvalidImage, outMessage, "The image is incomplete.");

  esp_err_t result = esp_ota_end(m_handle);
  m_hasBegunWriting = false; // esp_ota_end() frees the handle even when it fails
  if (result == ESP_ERR_OTA_VALIDATE_FAILED)
    return fail(Outcome::kInvalidImage, outMessage, "The image is corrupt: its checksum or SHA-256 hash doesn't match. Nothing was changed.");
  if (result != ESP_OK)
    return fail(Outcome::kInternalError, outMessage, std::string("Finishing the update failed: ") + esp_err_to_name(result));

  result = esp_ota_set_boot_partition(m_partition);
  if (result != ESP_OK)
    return fail(Outcome::kInternalError, outMessage, std::string("Switching to the new firmware failed: ") + esp_err_to_name(result));

  const esp_app_desc_t* description = reinterpret_cast<const esp_app_desc_t*>(m_header.data() + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
  ESP_LOGI(kTag, "version %s verified in %s; it boots next", fixedString(description->version).c_str(), m_partition->label);
  // The transmitter stays suspended until the restart.
  return Outcome::kOK;
}

void FirmwareUpdater::abort() {
  if (!m_isUpdating.load())
    return;
  if (m_hasBegunWriting)
    esp_ota_abort(m_handle);
  m_hasBegunWriting = false;
  if (m_isTransmitterSuspended)
    m_transmitter->resume();
  m_isTransmitterSuspended = false;
  m_isUpdating.store(false);
  ESP_LOGW(kTag, "update abandoned after %u of %u bytes", static_cast<unsigned>(m_receivedBytes), static_cast<unsigned>(m_imageBytes));
}

void FirmwareUpdater::scheduleRestart(uint32_t delayMs) {
  const esp_timer_create_args_t timerArgs = {
    .callback = restartNow,
    .arg = this,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "restart",
    .skip_unhandled_events = true,
  };
  if (!m_restartTimer && esp_timer_create(&timerArgs, &m_restartTimer) != ESP_OK) {
    restartNow(this);
    return;
  }
  ESP_LOGI(kTag, "restarting in %u ms", static_cast<unsigned>(delayMs));
  esp_timer_start_once(m_restartTimer, uint64_t{delayMs} * 1000);
}

bool FirmwareUpdater::isRunningImagePendingVerify() {
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  const esp_partition_t* running = esp_ota_get_running_partition();
  return running && esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
}

void FirmwareUpdater::confirmRunningImage() {
  const esp_err_t result = esp_ota_mark_app_valid_cancel_rollback();
  if (result == ESP_OK)
    ESP_LOGI(kTag, "running firmware confirmed; rollback cancelled");
  else
    ESP_LOGE(kTag, "confirming the running firmware failed: %s", esp_err_to_name(result));
}

void FirmwareUpdater::logRunningImage() {
  const esp_app_desc_t* description = esp_app_get_description();
  const esp_partition_t* running = esp_ota_get_running_partition();
  ESP_LOGI(kTag, "version %s built %s %s, running from %s%s", fixedString(description->version).c_str(), fixedString(description->date).c_str(), fixedString(description->time).c_str(),
    running ? running->label : "?", isRunningImagePendingVerify() ? " (new, pending verification: rolls back if it resets before going online)" : "");
}

FirmwareUpdater::Outcome FirmwareUpdater::checkHeader(std::string& outMessage) const {
  esp_image_header_t header;
  esp_app_desc_t description;
  std::memcpy(&header, m_header.data(), sizeof(header));
  std::memcpy(&description, m_header.data() + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t), sizeof(description));

  // A bootloader image has the same image header but no app description.
  if (header.magic != ESP_IMAGE_HEADER_MAGIC || description.magic_word != ESP_APP_DESC_MAGIC_WORD) {
    outMessage = "This isn't an ESP32 app image. Upload the build's firmware.bin (not bootloader.bin, partitions.bin, or a merged image).";
    return Outcome::kInvalidImage;
  }
  if (header.chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) {
    outMessage = "This image is for a different ESP32 chip.";
    return Outcome::kInvalidImage;
  }
  const std::string projectName = fixedString(description.project_name);
  const std::string ownProjectName = fixedString(esp_app_get_description()->project_name);
  if (projectName != ownProjectName) {
    outMessage = "This image is for another project (\"" + projectName + "\"), not " + ownProjectName + ".";
    return Outcome::kInvalidImage;
  }
  ESP_LOGI(kTag, "image: version %s built %s %s", fixedString(description.version).c_str(), fixedString(description.date).c_str(), fixedString(description.time).c_str());
  return Outcome::kOK;
}

FirmwareUpdater::Outcome FirmwareUpdater::startWriting(std::string& outMessage) {
  std::string message;
  const Outcome outcome = checkHeader(message);
  if (outcome != Outcome::kOK)
    return fail(outcome, outMessage, message);

  ESP_LOGI(kTag, "suspending the transmitter");
  m_isTransmitterSuspended = true; // resume() is harmless even if suspend() times out
  if (!m_transmitter->suspend(kSuspendTimeoutMs))
    return fail(Outcome::kInternalError, outMessage, "The transmitter didn't stop.");

  // Sequential writes erase the slot one sector at a time as data arrives, rather than all of it
  // up front.
  esp_err_t result = esp_ota_begin(m_partition, OTA_WITH_SEQUENTIAL_WRITES, &m_handle);
  if (result == ESP_ERR_OTA_ROLLBACK_INVALID_STATE)
    return fail(Outcome::kBusy, outMessage, "The running firmware hasn't confirmed itself yet.");
  if (result != ESP_OK)
    return fail(Outcome::kInternalError, outMessage, std::string("Starting the update failed: ") + esp_err_to_name(result));
  m_hasBegunWriting = true;

  result = esp_ota_write(m_handle, m_header.data(), m_header.size());
  if (result != ESP_OK)
    return fail(Outcome::kInternalError, outMessage, std::string("Writing the flash failed: ") + esp_err_to_name(result));
  return Outcome::kOK;
}

FirmwareUpdater::Outcome FirmwareUpdater::fail(Outcome outcome, std::string& outMessage, const std::string& message) {
  ESP_LOGE(kTag, "update failed: %s", message.c_str());
  outMessage = message;
  abort();
  return outcome;
}

void FirmwareUpdater::restartNow(void*) {
  ESP_LOGI(kTag, "restarting");
  esp_restart();
}
