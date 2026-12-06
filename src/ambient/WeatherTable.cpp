#include "ambient/WeatherTable.h"

#include <cassert>

void WeatherTable::setCity(size_t cityIndex, const CityWeather& weather) {
  assert(cityIndex < kCityCount);
  const std::lock_guard<std::mutex> lock(m_mutex);
  m_cities[cityIndex] = weather;
}

void WeatherTable::clearCity(size_t cityIndex) {
  assert(cityIndex < kCityCount);
  const std::lock_guard<std::mutex> lock(m_mutex);
  m_cities[cityIndex].reset();
}
