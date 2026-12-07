# FLEX frame generator for the Ambient Flurry — specification & reference

Goal: replace the dead FLEX pager receiver module with an emulator (planned: ESP32-C6, PARLIO)
that drives the PIC18F25K20's FSK inputs with a synthesized FLEX bitstream carrying time and
weather. No firmware changes on either MCU.

Reference implementation: `tools/flex_gen.py` (pure Python, no dependencies).
Validation harness: `tools/pic18emu.py` + `tools/flurry_sim.py` run the **real**
`flurry_full.bin` in a PIC18 emulator and feed it the generated bitstream on RB0 (§9).

Status of each statement: **[V]** validated end-to-end on the emulated firmware,
**[C]** read from the firmware, **[I]** inference / not yet tested on hardware, **[H]** confirmed on
the real clock with the ESP32-C6 emulator (§12).

---

## 1. Electrical interface

| Radio-module pin | PIC/Host pin | Direction (emulator view) | Semantics / What the emulator does |
|---|---|---|---|
| **[1]** Alarm Out | RC5 | output | hold **low** (high = "radio VBAT < 1.05 V", reported to the display) [C] |
| **[2]** FSK Out 1 (FSKO1) | RB0/INT0 | **output** | FLEX bitstream, `RB0 = NOT D` (§3) [V] |
| **[3]** FSK Out 2 (FSKO2) | RB1 | output | hold **low** (only used in 4-level modes) [V] |
| **[4]** QC1/QC2 | RA2 | input | slicer quick-charge request; ignore [C] |
| **[5]** VBAT | 1.5v | | Radio chip power supply |
| **[6]** FIL VAR | RC2 | input | 1 = 1600 sym/s filter; ignore [C] |
| **[7]** VIO  | 3.3v | | Pull-up reference voltage for Alarm Out, FSKO1, FSKO2 |
| **[8]** N/C  | | | |
| **[9]** Battery Saving Control | RA1 | input | high = PIC wants to receive; may be used to gate transmission/power, or ignored [C] |
| **[10]** GND | | | common ground required |

* Remove or disconnect the radio module (or at least its FSKO outputs); don't drive against
  its output stage.
* **[I] Check voltage levels before connecting**: measure the PIC's VDD and the module's
  supply. If the PIC runs at 3.3 V the ESP32-C6's GPIOs can drive RB0/RB1 directly; a
  ~1 kΩ series resistor is cheap insurance.
* The emulator never needs to talk to the display MCU.

## 2. Timing

| Parameter | Value | Notes |
|---|---|---|
| Bit rate | **1600 bit/s** (625 µs/bit), 2-level | the PIC also understands 3200/6400, not needed [C] |
| Frame | **3000 bits = 1.875 s** exactly | |
| Frame numbering | 128 frames per 4-minute cycle, 15 cycles per hour | |
| Frame alignment | frame `f` of cycle `c` starts at `hh:00:00 + c·240 s + f·1.875 s` **UTC** | the clock's minutes/seconds are *derived from* (c, f) [V] |
| Bit-clock accuracy | **±100 ppm** relative to the PIC's 9.8304 MHz crystal (design target) | measured tolerance on the emulated firmware with a frame filled to the last block: ±150 ppm OK, −200 ppm fails, +200 ppm OK [V]. The PIC samples the data blocks open-loop (it disables edge tracking after sync-2). The firmware's bit-rate trim (`kBitRateTrimPPM`, §12) centres this window on the real PIC |
| Jitter | keep edges within a few µs | the PIC samples at mid-bit (±~150 µs of margin before clock error) [I] |
| Transmission | **continuous**, every frame | the PIC tracks frames and wakes ≈20 ms before each; with gaps it falls back to continuous search, which also works [C] |
| Absolute UTC alignment | as good as practical (tens of ms) | sets the seconds of the clock; FLEX itself is GPS-synchronised |

Frames with no message still carry sync + FIW + BIW + idle codewords (`build_frame_words([])`).

## 3. Bit polarity

The PIC decodes `D = NOT(RB0)` [V][H]. All layouts below are in **D-space**; invert when driving
RB0. With the PIC's debug output enabled, it prints `^` on correct lock and `` ` `` when locked
on the inverted pattern (no data decoded) [V].

## 4. Frame layout (1600 bit/s, 2-level, phase A only)

| Bit offset | Length | Content (D-space) |
|---|---|---|
| 0 | 32 | bit sync: `1010…` |
| 32 | 32 | A word `0x78F35939`, **MSB first** |
| 64 | 16 | B word `0x5555` (alternating; not checked) |
| 80 | 32 | ~A word `0x870CA6C6`, MSB first |
| 112 | 32 | FIW codeword, **LSB first** |
| 144 | 40 | sync-2: alternating bits (content not checked, edges used for phase lock) |
| 184 | 2816 | 11 blocks × 256 bits, interleaved (§6) |

Sync-2 must be exactly 40 bits: the PIC counts 25 ms and then starts de-interleaving [C][V].

## 5. Codewords

32-bit codeword, transmitted bit 0 first:

| Bits | Content |
|---|---|
| 0–20 | 21 information bits |
| 21–30 | BCH(31,21) parity |
| 31 | even parity over bits 0–30 (not checked by the PIC) |

**BCH convention (critical):** bit `i` of the codeword is the coefficient of `x^(30−i)`
(determined from the PIC's syndrome loop 0x314C and bit-flip routine 0x310A). Generator
`g(x) = x¹⁰+x⁹+x⁸+x⁶+x⁵+x³+1` (0x769), field GF(32) with `x⁵+x²+1`. Systematic encoding:

```
m(x) = Σ info_i · x^(30−i)          (i = 0..20)
p(x) = m(x) mod g(x)
codeword bit (30−k) = coefficient of x^k in p(x)   (k = 0..9  → bits 21..30)
```

The PIC corrects up to 2 bit errors; a word with 3+ errors poisons the record it's in.

**4-bit checksum** (FIW, BIW, vector words), bits 0–3:
`~(nib(4..7) + nib(8..11) + nib(12..15) + nib(16..19) + bit20) & 0xF`.

### Test vectors [V: these exact words decoded on the emulated PIC]

| Input | Codeword (hex, bit 0 = LSB) |
|---|---|
| info 0x000000 | `00000000` |
| info 0x1FFFFF | `FFFFFFFF` |
| info 0x000001 | `96E00001` |
| info 0x100000 | `CB700000` |
| data aw1 0x00296E | `5CA0296E` |
| data aw2 0x1FFFDA | `23FFFFDA` |
| personal aw1 0x0012A1 | `9CE012A1` |
| personal aw2 0x1FFFD9 | `18DFFFD9` |
| FIW cycle 1, frame 112 | `35407017` |
| FIW cycle 0, frame 0 | `C140000F` |
| BIW1 addr start 1, vector start 3 | `B5400C03` |
| vector type 5, start 5, 3 words | `B420C2D4` |

Whole-frame vector: cycle 1 / frame 112 (2026-12-01 18:07:30 UTC) carrying one data message
with the time record `!T'%(   5!,2!(` → RB0 levels packed MSB-first = 375 bytes, SHA-256
`c47f699c769cdc5cd3c5fde1499a6ef4f7ac0202eb13121d9f5a0164d2f8fe18`, starting
`55555555870ca6c6aaaa78f3593917f1fd53555555555569…` (`python tools/flex_gen.py` prints it).

## 6. Blocks and interleaving

The 88 phase-A codewords `W[0..87]` form 11 blocks of 8. Block `b` is sent as

```
for k in 0..31:            # bit index within codeword
    for j in 0..7:         # codeword within block
        send bit k of W[8b + j]
```

## 7. Frame content (one or two messages per frame)

| Word | Content |
|---|---|
| 0 | BIW1: E = 0 (address field starts at word 1), vector field start `V = 1 + 2n`, priority 0, carry-on 0 |
| 1 … 2n | long addresses, 2 words each (aw1, aw2) |
| V … V+2n−1 | per message: vector word (type 5, start word, N = 1 + body words), then the alphanumeric header word |
| V+2n … | message bodies |
| rest | idle codewords (`0x1FFFFF` info) |

Alphanumeric header word: bits 0–9 K checksum, bit 10 C = 0 (single fragment — required),
bits 11–12 F = 3, bits 13–18 message number, bit 19 R = 0, bit 20 M = 0.
Body: word 1 = signature S (7 bits) + 2 chars; following words 3 chars each (7 bits per char,
bits 0–6, 7–13, 14–20); pad with ETX (0x03).
`S = ~(Σ chars > 0x1F) & 0x7F` — verified by the PIC [V]. K is not checked by the PIC [C];
`flex_gen` computes the usual definition.

Rules learned from the firmware:
* **At most one message per address per frame** — the second one is ignored [V]. Concatenate
  records into one message instead [V].
* Data + personal message in the same frame is fine (different addresses) [C].
* Capacity: `start + body words ≤ 88` → ≈ 245 characters for one message per frame.
* Control characters inside Ambient records corrupt them; only use 0x20–0x7D.

Addresses (FLEX long addresses):

| Use | aw1 | aw2 | capcode |
|---|---|---|---|
| Weather/time data | 0x00296E | 0x1FFFDA | 3291502 |
| Personal messages | 0x0012A1 | 0x1FFFD9 | 3318433 |

## 8. Ambient payload

Details of every record: `Broadcast_data_format.md`. Encoders in `flex_gen.py`:

| Function | Produces | Verified |
|---|---|---|
| `time_record(utc, cycle, frame, max_age, dst)` | `!T` + 12 chars | [V] |
| `a_record(city, weekday, highs, lows, current, cur_code, day_codes)` | 8-day forecast, one city | [V] |
| `b_records(first_city, weekday, temps)` | current temperatures (22/body) | [V] |
| `c_records`, `k_records`, `g_records`, `h_records`, `i_records` | per-city packed values | [V] |
| `def_records(first_city, weekday, days, …)` | D/E/F partial forecasts | [V] (D) |
| `j_record(city, weekday, name)` | 25-char name | [V] |
| `v_record(expire_hour, mask)` | manifest | [C] only |
| `personal_message(device_id, text)` | personal message text | [V] |

Payload rules:
1. **Send the time first.** `~` records are ignored until the clock is valid. The `!T` record
   must start its message (the parser is only in its idle state at message start); `~` records
   may follow in the same message [V].
2. `!T` carries the **UTC** date and hour; the minute byte must be the minute of the frame
   that carries it (`cycle·4 + frame/32`), and `max_age` rejects stale records. `dst=True`
   clears flag bit 3 → the PIC adds an hour in DST-capable zones [C].
3. Header weekday = the PIC's weekday of the **UTC date** (`pic_weekday()`, Monday = 0) for
   day 0 of the data. Day 0 should be "today"; the PIC re-aligns around its 11:00 UTC rollover
   [C][V].
4. The first `!T` after power-up (and the daily rollover at 11:00 UTC) makes the PIC rewrite
   all 152 city slots in the 24AA128. On hardware that takes ~2–3 s of I2C traffic [I]; in the
   emulator (instant I2C) the rest of that frame was already lost (`#ERR3D`). **Don't put
   anything else in the frame that carries the first time sync, and repeat data periodically.**
5. The PIC wipes all weather at power-up, so the generator should cycle the full data set
   continuously (e.g. time every minute; each city's `A` record every few minutes).
6. City index ↔ city on the display: menu number N = city index N − 1, cities in alphabetical
   order by state, then city (1 = AK, Anchorage … 152 = WY, Cheyenne) [H] (§13).

Bandwidth: one frame carries ~245 chars ≈ 6 `A` records (35 chars each) or a 152-city `B` set
(221 chars). All 152 cities' `A` records take ~26 frames ≈ 49 s.

## 9. Reference implementation & emulator validation

```
python tools/flex_gen.py                     # self-checks + one frame hex dump
python tools/flurry_sim.py                   # boot real firmware, 9 frames, query results
python tools/flurry_sim.py --all             # + C/K/G/H/I/D records
python tools/flurry_sim.py --fullframe --ppm=150 --frames=5   # clock-tolerance test
python tools/flurry_sim.py --invert --frames=4                # polarity diagnostic
python tools/flurry_sim.py --sleep           # PIC allowed to sleep between frames
python tools/flurry_sim.py --combo --frames=7                 # !T + ~ records in one message
```

`flurry_sim.py` boots the firmware (it prints its normal banner and passes its own EEPROM,
pager-line, shorts and crystal self-tests), enables debug (`~C(`), streams frames on RB0,
then queries the PIC as the display would (`~QG`, `~QT`, `~QW c`, `~QM`) and checks the reply
checksums.

Results (2026-12-01):

| Test | Result |
|---|---|
| Sync / polarity | `^` every frame; inverted stream → `` ` `` and nothing decoded |
| Time | record sent in cycle 1 frame 114 (18:07:33.75 UTC); queried 7 frames later: `~QG` = 2026-12-01 18:07:47, `~QT` = 14:07:47 (zone 0, UTC−4) |
| `A` + `J` | city 5: highs/lows (2.5 °F steps), current code, 7 day codes, name all returned |
| `B` | current temps + trend (falling 55→35 °F) |
| `C/K/G/H/I/D` | all fields returned exactly as encoded |
| Personal message | `~QM` returns the text |
| Clock error | full frame decodes at ±150 ppm and +200 ppm; fails at −200 ppm |
| Two messages, same address, one frame | second ignored |
| Sleep enabled | PIC sleeps/wakes per frame, all data received |

Emulator limitations: I2C EEPROM writes are instantaneous (real 24AA128 needs ~5 ms per
page); the INT0 input is ideal (no noise); the display MCU is not emulated (RB2 low or high
by script).

## 10. Bring-up on the real clock

1. Power the clock with the radio module's FSKO1/FSKO2/Alarm lines disconnected; drive RB0
   from the emulator, RB1 and RC5 low.
2. Passive check: watch the PIC's TX (RC6, J4 pin 4) at 115200 8N1. Without debug you will see
   the display MCU's queries echoed and the PIC's answers; after a `!T` the `~QG`/`~QT`
   answers (if the display uses them) switch from zeros to the time.
3. Debug traces need `~C(` sent to the PIC's RX, which the display MCU also drives — only do
   that with a series resistor / while the display holds the line idle, or skip it.
4. Start with time only, then one `A` record for a city index, and see what the display
   shows.

## 11. ESP32-C6 / PARLIO notes [I]

* Data: 2 PARLIO data lines (RB0, RB1) or 1 line (RB1 tied low separately). One frame at
  1 sample/bit is 3000 samples (375 bytes at 1 bit/sample); generate frame `n+1` while frame
  `n` is being sent (ping-pong DMA buffers).
* Bit clock: 1600 Hz from a crystal-derived source. If the PARLIO TX clock divider cannot reach
  1600 Hz directly (check the C6 TRM for the divider range), oversample: e.g. 16 samples per bit
  at 25.6 kHz. Any integer oversampling ratio is fine; what matters is the ±100 ppm bit-rate
  accuracy.
* Start each frame on a timer compare scheduled from SNTP/UTC time so that frame boundaries
  stay aligned to `hh:00:00 + n·1.875 s`. Continuous back-to-back transmission keeps the
  bit clock phase-continuous; re-align only if the error grows beyond a few ms.
* Keep the transmitter running even with nothing to send (empty frames), so the PIC stays
  locked.

## 12. Hardware results (2026-12-05)

Firmware at commit `20002e5` on an ESP32-C6 wired per `CLAUDE.md`, driving the real Flurry:

* **PARLIO:** 40 MHz XTAL / 3125 = 12.8 kHz, 8 samples per bit, 2 data lines (FSKO2 held at 0),
  one transaction per frame. A 16 MS/s logic-analyzer capture decodes with no BCH errors
  (`host/decode_capture.py`) [H].
* **Inter-frame gap:** the firmware's own drift log (measured with esp_timer, which runs from
  the same crystal as the PARLIO clock) shows the per-transaction restart gap is only
  **≈3.5 µs per frame** (≈113 µs per minute). The drift correction trims 2 bits of bit sync when
  the predicted drift exceeds 1.25 ms: one shortened frame every ≈11 minutes; drift stays within
  0..+1.26 ms (including a ≈78 µs start offset) [H].
* **Crystal vs logic analyzer:** the logic analyzer measures 1.875095 s burst to burst, i.e. the
  ESP32 crystal and the analyzer's timebase differ by ≈49 ppm. Not yet known which one is off;
  check with the oscilloscope on the 12.8 kHz sample clock (GPIO14), or with the clock error
  against NTP, which the `NTP` log tag reports in ppm at every 12-hourly resync. The bit-rate
  budget is ±100 ppm against the PIC's crystal.
* **Signal meter flicker:** while weather was being sent, the display's signal meter jumped
  between 3 and 1 bars. Time-sync-only frames never did this. The meter is the PIC's
  per-frame BCH summary (docs/Host_UART_protocol.md, reception quality), and weather frames run
  to the last blocks, where bit-clock error shows first. This points to the bit rate being near
  the edge of the PIC's tolerance window [H/I].
* **Bit-rate trim:** `FlexSampleEncoder` shifts the bit rate within each frame by whole ppm
  (`kBitRateTrimPPM` in `app_main.cpp`, > 0 = faster). It dithers bit lengths between 7, 8 and
  9 samples, so no edge is more than half a sample from its ideal time. Frame lengths and timing
  are unchanged. On the emulated PIC with a −200 ppm crystal mismatch, every weather frame reads
  quality 1 untrimmed and 3 with a −200 ppm trim (`host/simulate_trim.py`, which takes `--ppm`,
  `--trim` and `--frames`) [V].
  **Sweep procedure:** with weather frames on air, use the serial monitor keys ('+'/'-' ±10 ppm,
  ']'/'[' ±50 ppm, '0' back to `kBitRateTrimPPM`, '?' show). A change reaches the air about
  three frames later. Step one way until the meter starts dropping below 3, note the trim,
  then do the same the other way. Set `kBitRateTrimPPM` to the midpoint (the emulated window is
  ≈380 ppm wide).
  **Result (2026-12-06):** on this ESP32 and Flurry, the meter holds 3 bars from +50 to +150 ppm.
  `kBitRateTrimPPM` = +100. The real window is only ≈100 ppm wide, much narrower than emulated,
  so edge shape or sample-point offset on the real input probably eats into the margin. That
  leaves ±50 ppm for crystal drift with temperature and age. If the meter ever flickers again,
  sweep again, or cap the frame fill so data ends earlier in the frame [H].
* **Time sync:** on the first frames the display went from "Searching" to "IN NETWORK-PLS WAIT
  1 HR"; within about 2 minutes it showed the correct local time (Eastern zone, `dst=false` →
  UTC−5) [H].
* **`~QT` reply** (PIC → display), inferred from 5 samples:
  `<year−2000> <month> <day> <local hour> <minute> 00 00 <checksum> 01`, with checksum =
  (0x2D + sum of the first seven bytes) & 0xFF. Before any time sync: `00 00 00 00 00 00 2D 01`.
  Example: 2026-12-05 13:05 local → `1A 0C 05 0D 05 00 00 6A 01`.

## 13. Weather on hardware (2026-12-06)

Two synthetic patterns on the display: commit `bf8c4b5` (every city reports its own index) and
commit `16b29d7` (every condition code listed in the city names, candidate pollen fields swept
one block of cities at a time):

* **City numbering:** menu number N shows city index N − 1, for all 152 cities [H].
* **Name:** the `J` name is shown as the selected city's text line [H].
* **Days:** "today" = forecast day 0, "tomorrow" = day 1, both for high/low and for the icon.
  The forecast's day 0 must be the city's local date (§8 rule 3) [V][H].
* **"IN NETWORK-PLS WAIT 1 HR"** replaces the name while the selected city has no valid current
  temperature (T1 = 0x80/0x81) [H].
* **Current temperature range:** the PIC reports °F as a signed byte, so 127 °F shows as "no
  data", and from 130 °F up the display shows negative values (130 → −126). The encoders cap the
  current and second temperatures at 126 °F [H].
* **Condition codes:** code = 48·w + k, w = wind icon (0 none, 1 light, 2 heavy), k = 0–46
  [H: every k without wind; the light-wind block's ends (47–49, 94–95) and the heavy-wind block's
  start (96–97)]. 0xFF shows no icon. "Light" and plain rain/snow are visibly different icons.

  | k | Icons |
  |---|---|
  | 0 | none (wind icon only, if any) |
  | 1 | sun |
  | 2–14 | series S, all day |
  | 15–27 | series S + "am" |
  | 28–40 | series S + "pm" |
  | 41, 42 | cloudy, lightning, light rain / rain |
  | 43, 44 | cloudy, lightning, light rain, "am" (both) |
  | 45, 46 | cloudy, lightning, light rain, "pm" (both) |

  Series S (13 entries): partly cloudy; cloudy; partly cloudy + light rain; partly cloudy + rain;
  cloudy + light rain; cloudy + rain; cloudy + light snow; cloudy + snow; cloudy + light rain +
  light snow; cloudy + rain + snow; cloudy + rain + light snow; cloudy + light rain + snow;
  partly cloudy again (13th entry, meaning unknown).

  The PIC's CM() map (0–0x2F +1, 0x30–0x5E unchanged, 0x5F–0x8F −1) turns the three 48-code
  blocks into 47-code blocks for the display, so k = 47 of the first two blocks folds onto k = 0
  of the next block: 47 and 48 both show light wind alone, 94 and 95 the same icon. Encoded by
  `AmbientRecords::conditionCode(WeatherCondition)`.
* **Today's icon** comes from day 0's condition code; the current condition code (rec[0]) is not
  shown [H].
* **High-pollen icon:** shown exactly when the `I` record's first flag is 0 (the PIC reports the
  inverted flag to the display: `~QW` byte 14 bit 0 = 1). The second flag, H, K, wind and the
  current condition code make no difference [H: pollen experiment pattern after a clock reboot,
  12 combinations of H / K / wind / condition × all 4 flag pairs]. Encoded by
  `AmbientRecords::pollenValue()` with the second flag 0. (Earlier, sparser observations that
  seemed to show (0, 0) without the icon were taken without rebooting the clock, and are
  superseded by this test.)
* **Fields with no visible effect:** current condition code (not shown as an icon), the `I`
  second flag, `K`, `G` (the wind icon is part of the condition code instead) and `H` [H].
* **Reception:** city 34 once showed an invalid temperature that was corrected on a later pass.
