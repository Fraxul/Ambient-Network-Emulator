#pragma once

#include "ambient/AmbientRecords.h"
#include "ambient/IRecordSource.h"

#include <cstdint>
#include <string>
#include <vector>

class WeatherTable;

// Broadcasts the contents of a WeatherTable continuously. The Flurry wipes its weather at power-up
// and expects it to be repeated, so this source cycles through a fixed list of records covering
// every city, appending as many whole records as fit to each frame's message and picking up
// where it left off in the next frame. Records are encoded from the table as they are sent, so
// table updates go out within one pass.
//
// One pass: optionally a 'V' manifest, an 'A' forecast record per city, 'K', 'G', 'H' and 'I'
// records for all cities (in whole bodies; the last body of each type is shifted back to end at the
// last city), then a 'J' name record per city. Cities without data are skipped (A, J) or sent as
// "no data / unchanged" (packed records). A full table takes about 46 frames (86 s).
//
// Register after TimeSyncSource: the time record must start the message.
class WeatherBroadcastSource final : public IRecordSource {
public:
  // `weatherTable` must outlive the source.
  explicit WeatherBroadcastSource(const WeatherTable* weatherTable);

  Continuation appendRecords(const FlexFrameTime&, std::string& message, size_t maxMessageLength) override;

  // The 'V' manifest only feeds the PIC's optional "scheduled receiver power-down" (enabled by
  // the display through register 0x1D bit 1): once every announced type has arrived for all
  // cities, the PIC may stop receiving until the manifest expires, delaying updates. Off by
  // default.
  void setManifestEnabled(bool isManifestEnabled) { m_isManifestEnabled = isManifestEnabled; }

  size_t recordsPerPass() const { return m_records.size(); }
  uint32_t completedPassCount() const { return m_completedPassCount; }

private:
  enum class RecordKind {
    kManifest,
    kForecast,
    kPacked,
    kCityName,
  };

  struct RecordSlot {
    RecordKind kind;
    AmbientRecords::PackedRecordType packedType; // kPacked only
    uint32_t firstCity;
  };

  void addPackedRecordSlots(AmbientRecords::PackedRecordType);
  // Encodes the record for `slot` as of the frame at `frameTime`; empty if there is nothing to send.
  std::string encodeRecord(const RecordSlot&, const FlexFrameTime&) const;
  std::string encodeForecastRecord(uint32_t city, int64_t frameUnixDay) const;
  std::string encodePackedRecord(AmbientRecords::PackedRecordType, uint32_t firstCity, uint32_t weekday) const;

  const WeatherTable* m_weatherTable;
  std::vector<RecordSlot> m_records;
  bool m_isManifestEnabled = false;
  size_t m_nextRecord = 0;
  uint32_t m_completedPassCount = 0;
};
