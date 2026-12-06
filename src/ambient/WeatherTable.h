#pragma once

#include "ambient/AmbientRecords.h"
#include "ambient/CityWeather.h"

#include <array>
#include <cstddef>
#include <mutex>
#include <optional>

// Current weather for all of the Flurry's cities, shared between whatever produces it (the
// synthetic test pattern now, a weather-service client later) and the WeatherBroadcastSource,
// which reads it from the transmitter task. Thread-safe.
class WeatherTable {
public:
  static constexpr size_t kCityCount = AmbientRecords::kCityCount;

  void setCity(size_t cityIndex, const CityWeather&);
  void clearCity(size_t cityIndex);

  // Calls visitor(size_t cityIndex, const CityWeather* weather) for `count` cities starting at
  // `firstCity`, with weather = nullptr for cities without data. Holds the table lock throughout,
  // so the visitor should only read what it needs.
  template <typename Visitor>
  void visitCities(size_t firstCity, size_t count, Visitor&& visitor) const {
    const std::lock_guard<std::mutex> lock(m_mutex);
    for (size_t cityIndex = firstCity; cityIndex < firstCity + count && cityIndex < kCityCount; ++cityIndex) {
      const std::optional<CityWeather>& city = m_cities[cityIndex];
      visitor(cityIndex, city ? &*city : nullptr);
    }
  }

private:
  mutable std::mutex m_mutex;
  std::array<std::optional<CityWeather>, kCityCount> m_cities;
};
