# National Weather Service API responses

Saved on 2026-12-07 around 04:45 UTC (Sunday evening, 2026-12-06, US Eastern) for 41.12, -75.909
(Mountain Top, PA), requested with `Accept: application/geo+json`:

| File | URL |
|---|---|
| `points.json` | https://api.weather.gov/points/41.12,-75.909 |
| `forecast.json` | https://api.weather.gov/gridpoints/BGM/73,13/forecast |
| `hourly.json` | https://api.weather.gov/gridpoints/BGM/73,13/forecast/hourly |

`HostTest nws host/fixtures/nws` (run by `host/build_and_test.cmd`) checks the parsers and the
conversion to `CityWeather` against them. The expected values in `host/HostTest.cpp` are specific to
these files, so if they're replaced, update the checks too.
