# Ambient Network Emulator

ESP32-C6 firmware that stands in for the FLEX pager receiver of an Ambient Flurry alarm clock and
broadcasts the time and weather the way the discontinued Ambient Information Network did. Protocol details: [docs/FLEX_generator_spec.md](docs/FLEX_generator_spec.md).

## Layout

| Path | Contents |
|---|---|
| `src/flex/` | FLEX codewords (`FlexCodeword`), frame assembly (`FlexFrameBuilder`), frame timing on the UTC grid (`FlexFrameTime`), PARLIO transmitter (`FlexTransmitter`, ESP-only) |
| `src/ambient/` | Ambient record encoders (`AmbientRecords`), per-frame message composition (`BroadcastScheduler`) from `IRecordSource`s (`TimeSyncSource`, `WeatherBroadcastSource`), city weather model and store (`CityWeather`, `WeatherTable`), bring-up test pattern (`SyntheticWeather`) |
| `src/common/` | UTC calendar math, US time zones and DST (`USTimeZone`), streaming JSON parser (`JSONStreamParser`), logging shim |
| `src/weather/` | National Weather Service API response readers (`NWSResponseParsers`) and conversion to `CityWeather` (`NWSConversion`); portable |
| `src/net/` | settings in NVS (`SettingsStore`), Wi-Fi client and setup portal (`WiFiManager`), captive-portal DNS (`CaptiveDNSServer`, `CaptiveDNSResponder`), configuration web server and JSON API (`WebServer`), NTP (`NTPClient`), weather fetching (`WeatherClient`), over-the-air firmware updates (`FirmwareUpdater`) |
| `www/` | the configuration web page; packed into the firmware at build time by `tools/pack_www.py` |
| `src/SelfTest.cpp` | spec test vectors; runs at boot and on the host |
| `host/` | host-side tests and bring-up tools; `simulate_weather.py` streams the generated frames into the emulated PIC and checks its `~QW` replies; `mock_web_server.py` serves `www/` with a simulated device API; `fixtures/nws/` holds saved NWS API responses for the tests |
| `tools/` | build-time scripts: web UI packing, firmware version, Wi-Fi upload target |

Weather is produced into the `WeatherTable` by `WeatherClient` (or, for display tests, by
`SyntheticWeather`: see `kShouldBroadcastTestPattern` in `src/app_main.cpp`) and broadcast
independently by `WeatherBroadcastSource`, which cycles through every city's records.

## Building

* Firmware: `pio run`, `pio run -t upload` (USB), `pio run -t ota` (over Wi-Fi, see below),
  `pio device monitor`. The firmware's version string is `git describe --always --tags --dirty`;
  `tools/pio_project_version.py` makes PlatformIO reconfigure when it changes, so it is always
  current.
* Host tests (MSVC): `host\build_and_test.cmd` builds everything except the transmitter and the
  network code, runs the self-test, checks the NWS readers against `host/fixtures/nws/`, and
  compares generated frames bit-for-bit with `docs/tools/flex_gen.py`.
* Web UI: edit files in `www/`. Every `pio run` repacks them into
  `.pio/build/<env>/generated/WebAssets.cpp` (gzipped, with ETags); the file is rewritten, and
  recompiled, only when something in `www/` changed. To work on the page without flashing, run
  `python -I host/mock_web_server.py` and open http://localhost:8000/.
* Flash layout (`partitions.csv`): two 1.75 MB OTA app slots. NVS sits where ESP-IDF's default
  table put it, so settings survive reflashing; only `pio run -t erase` clears them.

## Firmware updates

The build's `.pio/build/esp32c6/firmware.bin` is the update image. Two ways to install it over the
network:

* VS Code: PlatformIO > Project Tasks > esp32c6 > Custom > **Upload over Wi-Fi** (or `pio run -t ota`).
  It builds, uploads to `custom_ota_host` in `platformio.ini` (override with the `FLURRY_HOST`
  environment variable), and waits until the device runs the new version and has confirmed it.
* The setup page's Firmware section: choose `firmware.bin` and press Update.

What happens on the device (`FirmwareUpdater`):

1. The image's header is checked first: an ESP32-C6 app image of this project, no larger than a
   slot. Wrong files (`bootloader.bin`, `partitions.bin`, merged images) are rejected before
   anything changes.
2. The FLEX transmitter stops on a frame boundary (after the frames already queued, up to about
   5.6 s): restarting mid-frame can crash the Flurry.
3. The image is written to the inactive slot and verified (checksum and the SHA-256 hash appended to
   every image). If that fails, or the upload breaks off, nothing changes and the transmitter
   resumes.
4. The device restarts into the new image. The alarm clock gets no signal for about 20 seconds in
   all (stopping, writing, restarting, NTP).

Rollback: a new image boots unconfirmed and confirms itself once the station has an IP address.
If it resets before that (a crash, or a power cut), the bootloader goes back to the previous image.
This catches images that crash, not ones that hang. Rollback is a bootloader setting
(`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`), and the bootloader is only written over USB: a device
flashed before it was enabled needs one `pio run -t upload`.

If an update leaves the device unreachable, flash it over USB (`pio run -t upload`).

## Network setup

At boot the device opens an open Wi-Fi network named `Flurry-XXXX` (the last four hex digits of
its MAC address). Joining it from a phone or computer pops up the setup page, where you pick the
home network and set the NTP server and location. The setup network stays up for at least five
minutes, and until the device has joined the home network and no one has been connected to the
setup network for 30 seconds. It reopens if the home network has been unreachable for five
minutes.

On the home network the same page is at `http://flurry-xxxx.local/` or the device's IP address
(shown on the page after connecting, and in the serial log).

How the pop-up works: the setup network's DNS server answers every name with the device's own
address (192.168.71.1), and the web server redirects any request for another host there. So the
connectivity checks that iOS/macOS (`captive.apple.com`), Android (`connectivitycheck.gstatic.com`),
and Windows (`www.msftconnecttest.com`) make on joining a network get the setup page instead of
their expected answer, and the system shows it as a sign-in page.

## Time

The clock isn't battery-backed, so nothing is transmitted until the first NTP sync after boot. Until
then the alarm clock's signal meter reads zero, and the setup page says it is waiting for the time.
After that the device resyncs every 12 hours. A resync that moves the clock by more than 50 ms
restarts the FLEX stream on the new frame grid, leaving a gap of a few seconds on air.

## Weather

Weather comes from the US National Weather Service API (api.weather.gov, free, no key) for the
location set on the setup page. The Flurry's data model has 152 cities; the device sends the one
location's weather in all 152 slots, so whichever city the clock is set to shows it.

* The location is looked up (`/points`) at boot, when it changes, and once a day. That gives the
  forecast links, the place name (shown on the setup page), and the time zone, which sets the
  daylight-saving flag in the time records and is saved for the next boot.
* The clock's text line (the "city name" record) shows the current hour's short forecast, e.g.
  `RAIN SHOWERS`, updated every hour. It holds 25 characters, so longer texts are abbreviated the
  NWS way (`Slight Chance Rain And Snow Showers` -> `SLGT CHC RAIN/SNOW SHWRS`).
* The 12-hour forecast and the next 48 hours of the hourly forecast are fetched every hour (failed
  fetches are retried after 1 minute, doubling up to 30 minutes). The hourly response is read as a
  stream and the connection dropped after 48 hours, so it never has to fit in memory.
* At the start of every hour the current temperature moves to the new hour's forecast value, and
  at local midnight the forecast days roll over, without needing a fetch.
* Today = forecast day 0: the daytime period's high and icon, and tonight's low. In the evening the
  NWS drops today's daytime period, so the earlier high and icon are kept.
* Icons: NWS icon names map onto the Flurry's sky/rain/snow/thunderstorm icons; weather in only the
  first or second half of the day gets "am"/"pm", a chance of precipitation under 50% gets the
  "light" rain/snow icon, and wind of 15 mph or more (25 mph) the light (heavy) wind icon.
* Pollen isn't forecast by the NWS, so the pollen icon stays off.
* Until the first forecast arrives (or with no location set) the clock shows
  "IN NETWORK-PLS WAIT 1 HR". The setup page shows the place, how long ago the forecast was
  fetched, the current temperature, and the latest error.

## Formatting

C/C++ is formatted with clang-format 23 and the repo's `.clang-format`. A pre-commit hook rejects
commits whose staged C/C++ files are not formatted; enable it once per clone with
`git config core.hooksPath .githooks`. It finds clang-format through `$CLANG_FORMAT`,
`git config hooks.clangFormat`, `PATH`, or the copy bundled with the VS Code C/C++ extension, and
warns if that copy is not version 23 (other major versions format differently).

## Outputs

| GPIO | Signal |
|---|---|
| 19 | FSK Out 1: FLEX bitstream, 1600 bit/s, inverted (the PIC decodes D = NOT FSKO1) |
| 20 | FSK Out 2: low |
| 15 | debug: toggles at every frame boundary (LED) |
| 14 | debug: PARLIO sample clock, 12.8 kHz (8 samples per bit) |


## Electrical interface

| Radio-module pin | ESP32 pin | Direction (ESP32-centric) | Semantics |
|---|---|---|---|
| **[1]** Alarm Out | GND | | **must be tied to GND in hardware** -- floating high crashes the radio! (high = "radio VBAT < 1.05 V", treated as a hardware fault) |
| **[2]** FSK Out 1 (FSKO1) | GPIO19 | **output** | FLEX bitstream |
| **[3]** FSK Out 2 (FSKO2) | GPIO20 | output | hold **low** (only used in 4-level modes) |
| **[4]** QC1/QC2 | Not connected | input | slicer quick-charge request; ignore |
| **[5]** VBAT | Not connected | | Radio chip 1.5v power supply |
| **[6]** FIL VAR | Not connected | input | 1 = 1600 sym/s filter; ignore |
| **[7]** VIO  | | | Radio chip 3.3v I/O supply (for pull-ups on Alarm Out, FSKO1, FSKO2) |
| **[8]** N/C  | | | |
| **[9]** Battery Saving Control | Not connected | input | high = PIC/host wants to receive; may be used to gate transmission/power, or ignored |
| **[10]** GND | GND | | common ground required |

## Bring-up checks

1. Boot log shows `SelfTest: all N checks passed` and `stream started at cycle 0 frame …`.
2. Logic analyzer on GPIO19/20/15/14:
   * FSKO1 bit time 625 µs; FSKO2 stays low (if the data shows up on GPIO20 instead, the
     PARLIO bit order within a sample is reversed).
   * GPIO15 edges every 1.875 s; the gap between frames is visible as a pause in the GPIO14 clock.
   * Export FSKO1 as CSV (time, level) and run `python -I host/decode_capture.py capture.csv`:
     it prints each frame's interval, cycle/frame, codeword errors and decoded messages.
3. The firmware logs drift statistics once a minute; frame-length corrections should keep the
   drift within about ±1.3 ms.
4. Flurry: watch the PIC's serial output (115200 8N1); after a `!T` its answers to the display's
   `~QG`/`~QT` queries switch from zeros to the time.
5. Network: the boot log shows `WiFi: portal "Flurry-XXXX" open at http://192.168.71.1/`, then
   `scan found N networks`; once a home network is configured, `station connected to "…" as …`.
6. Weather: after the clock is set, `Weather: location: …; office …; time zone …`, then
   `forecast updated (14 + 48 periods)` with the free heap, and `now N F; today H/L F`, repeated
   at the start of every hour.
