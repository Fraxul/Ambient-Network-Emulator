#include "ambient/WeatherBroadcastSource.h"

#include "ambient/WeatherTable.h"
#include "common/Log.h"

namespace {

constexpr const char* kTag = "Weather";

// Record types announced in the manifest: everything one pass sends.
constexpr uint32_t kManifestTypes = AmbientRecords::kManifestForecast | AmbientRecords::kManifestSecondTemperature | AmbientRecords::kManifestWind | AmbientRecords::kManifestHRecord | AmbientRecords::kManifestIRecord | AmbientRecords::kManifestCityName;

// The manifest expires at the start of this many UTC hours from now; every pass refreshes it.
constexpr uint32_t kManifestLifetimeHours = 2;

} // namespace

WeatherBroadcastSource::WeatherBroadcastSource(const WeatherTable* weatherTable) :
  m_weatherTable(weatherTable) {
  using AmbientRecords::PackedRecordType;

  m_records.push_back({RecordKind::kManifest, {}, 0});
  for (uint32_t city = 0; city < AmbientRecords::kCityCount; ++city)
    m_records.push_back({RecordKind::kForecast, {}, city});
  addPackedRecordSlots(PackedRecordType::kSecondTemperature);
  addPackedRecordSlots(PackedRecordType::kWind);
  addPackedRecordSlots(PackedRecordType::kHRecord);
  addPackedRecordSlots(PackedRecordType::kIRecord);
  for (uint32_t city = 0; city < AmbientRecords::kCityCount; ++city)
    m_records.push_back({RecordKind::kCityName, {}, city});
}

void WeatherBroadcastSource::addPackedRecordSlots(AmbientRecords::PackedRecordType type) {
  // Whole bodies only: a short body would overwrite the cities after it. The last body is moved
  // back so that it ends at the last city, overlapping the one before it.
  const uint32_t citiesPerBody = AmbientRecords::packedRecordLayout(type).citiesPerBody;
  uint32_t firstCity = 0;
  for (; firstCity + citiesPerBody <= AmbientRecords::kCityCount; firstCity += citiesPerBody)
    m_records.push_back({RecordKind::kPacked, type, firstCity});
  if (firstCity < AmbientRecords::kCityCount)
    m_records.push_back({RecordKind::kPacked, type, AmbientRecords::kCityCount - citiesPerBody});
}

IRecordSource::Continuation WeatherBroadcastSource::appendRecords(const FlexFrameTime& frameTime, std::string& message, size_t maxMessageLength) {
  // Look at each slot at most once per frame, so a sparse table doesn't repeat within a frame.
  for (size_t attempt = 0; attempt < m_records.size(); ++attempt) {
    const std::string record = encodeRecord(m_records[m_nextRecord], frameTime);
    if (!record.empty()) {
      if (message.size() + record.size() > maxMessageLength)
        break; // send it in the next frame
      message += record;
    }
    if (++m_nextRecord == m_records.size()) {
      m_nextRecord = 0;
      ++m_completedPassCount;
      LOG_INFO(kTag, "weather pass %u complete", static_cast<unsigned>(m_completedPassCount));
    }
  }
  return Continuation::kContinue;
}

std::string WeatherBroadcastSource::encodeRecord(const RecordSlot& slot, const FlexFrameTime& frameTime) const {
  const int64_t today = frameTime.unixDay();
  const uint32_t weekday = AmbientRecords::picWeekday(today);
  switch (slot.kind) {
    case RecordKind::kManifest: {
      if (!m_isManifestEnabled)
        return {};
      const uint32_t hourUTC = static_cast<uint32_t>((frameTime.startUnixMs() / 3600000) % 24);
      return AmbientRecords::manifestRecord(hourUTC + kManifestLifetimeHours, kManifestTypes, weekday);
    }
    case RecordKind::kForecast:
      return encodeForecastRecord(slot.firstCity, today);
    case RecordKind::kPacked:
      return encodePackedRecord(slot.packedType, slot.firstCity, weekday);
    case RecordKind::kCityName: {
      std::string record;
      m_weatherTable->visitCities(slot.firstCity, 1, [&](size_t, const CityWeather* weather) {
        if (weather && !weather->name.empty())
          record = AmbientRecords::cityNameRecord(slot.firstCity, weekday, weather->name);
      });
      return record;
    }
  }
  return {};
}

std::string WeatherBroadcastSource::encodeForecastRecord(uint32_t city, int64_t frameUnixDay) const {
  std::string record;
  m_weatherTable->visitCities(city, 1, [&](size_t, const CityWeather* weather) {
    if (!weather)
      return;
    // The PIC accepts forecasts starting today or yesterday (UTC). Older data loses the days
    // that have passed; data starting in the future can't be sent yet.
    const int64_t startDay = weather->forecastStartUnixDay;
    if (startDay > frameUnixDay)
      return;
    const int64_t firstDay = startDay < frameUnixDay - 1 ? frameUnixDay - 1 - startDay : 0;
    if (firstDay >= static_cast<int64_t>(CityWeather::kForecastDayCount))
      return;
    const uint32_t weekday = AmbientRecords::picWeekday(startDay + firstDay);
    record = AmbientRecords::forecastRecord(city, weekday, *weather, static_cast<size_t>(firstDay));
  });
  return record;
}

std::string WeatherBroadcastSource::encodePackedRecord(AmbientRecords::PackedRecordType type, uint32_t firstCity, uint32_t weekday) const {
  using AmbientRecords::PackedRecordType;

  const uint32_t cityCount = AmbientRecords::packedRecordLayout(type).citiesPerBody;
  std::vector<uint32_t> values;
  values.reserve(cityCount);
  bool hasAnyData = false;
  const CityWeather noData;
  m_weatherTable->visitCities(firstCity, cityCount, [&](size_t, const CityWeather* weather) {
    hasAnyData = hasAnyData || weather;
    const CityWeather& city = weather ? *weather : noData;
    switch (type) {
      case PackedRecordType::kCurrentTemperature:
        values.push_back(AmbientRecords::currentTemperatureByte(city.currentTemperatureF));
        break;
      case PackedRecordType::kCurrentCondition:
        values.push_back(city.currentConditionCode);
        break;
      case PackedRecordType::kSecondTemperature:
        values.push_back(AmbientRecords::currentTemperatureByte(city.secondTemperatureF));
        break;
      case PackedRecordType::kWind:
        values.push_back(AmbientRecords::windValue(city.wind));
        break;
      case PackedRecordType::kHRecord:
        values.push_back(AmbientRecords::hRecordValue(city.hRecordValue));
        break;
      case PackedRecordType::kIRecord:
        values.push_back(AmbientRecords::iRecordValue(city.iRecordFirstFlag, city.iRecordSecondFlag));
        break;
    }
  });
  if (!hasAnyData)
    return {};
  return AmbientRecords::packedRecord(type, firstCity, weekday, values);
}
