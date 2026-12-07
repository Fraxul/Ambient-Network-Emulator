# Ambient Network Emulator

ESP32-C6 firmware that stands in for the FLEX pager receiver of an Ambient Flurry alarm clock and
broadcasts the time (and, later, weather) the way the discontinued Ambient Information Network
did. Protocol details: [docs/FLEX_generator_spec.md](docs/FLEX_generator_spec.md).

## Layout

| Path | Contents |
|---|---|
| `src/flex/` | FLEX codewords (`FlexCodeword`), frame assembly (`FlexFrameBuilder`), frame timing on the UTC grid (`FlexFrameTime`), PARLIO transmitter (`FlexTransmitter`, ESP-only) |
| `src/ambient/` | Ambient record encoders (`AmbientRecords`), per-frame message composition (`BroadcastScheduler`) from `IRecordSource`s (`TimeSyncSource`, `WeatherBroadcastSource`), city weather model and store (`CityWeather`, `WeatherTable`), bring-up test pattern (`SyntheticWeather`) |
| `src/common/` | UTC calendar math, logging shim |
| `src/net/` | settings in NVS (`SettingsStore`), Wi-Fi client and setup portal (`WiFiManager`), captive-portal DNS (`CaptiveDNSServer`, `CaptiveDNSResponder`), configuration web server and JSON API (`WebServer`) |
| `www/` | the configuration web page; packed into the firmware at build time by `tools/pack_www.py` |
| `src/SelfTest.cpp` | spec test vectors; runs at boot and on the host |
| `host/` | host-side tests and bring-up tools; `simulate_weather.py` streams the generated frames into the emulated PIC and checks its `~QW` replies; `mock_web_server.py` serves `www/` with a simulated device API |
| `tools/` | build-time scripts |

Weather is produced into the `WeatherTable` (for now by `SyntheticWeather`) and broadcast
independently by `WeatherBroadcastSource`, which cycles through every city's records.

## Building

* Firmware: `pio run`, `pio run -t upload`, `pio device monitor`.
* Host tests (MSVC): `host\build_and_test.cmd` builds everything except the transmitter, runs the
  self-test, and compares generated frames bit-for-bit with `docs/tools/flex_gen.py`.
* Web UI: edit files in `www/`. Every `pio run` repacks them into
  `.pio/build/<env>/generated/WebAssets.cpp` (gzipped, with ETags); the file is rewritten, and
  recompiled, only when something in `www/` changed. To work on the page without flashing, run
  `python -I host/mock_web_server.py` and open http://localhost:8000/.
* Flash layout (`partitions.csv`): two 1.75 MB OTA app slots. NVS sits where ESP-IDF's default
  table put it, so settings survive reflashing; only `pio run -t erase` clears them.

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
| 18 | Alarm Out: low |
| 15 | debug: toggles at every frame boundary (LED) |
| 14 | debug: PARLIO sample clock, 12.8 kHz (8 samples per bit) |


## Electrical interface

| Radio-module pin | ESP32 pin | Direction (ESP32-centric) | Semantics |
|---|---|---|---|
| **[1]** Alarm Out | GPIO18 | output | hold **low** (high = "radio VBAT < 1.05 V", reported to the display) |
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
