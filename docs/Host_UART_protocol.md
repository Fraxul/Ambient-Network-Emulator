# Flurry PIC ↔ display MCU ("host") UART protocol

UART on RC6/RC7, 8N1, ≈117 kbaud (115200 nominal; 9.8304 MHz/(4·21)). **[C]** = read from code,
**[I]** = inference. Whether the display MCU is actually wired to these pins is still to be
confirmed on the hardware.

## 1. Transport [C]

* The PIC is the server; the host starts every exchange with `~`.
* **Echo:** the PIC echoes nearly every byte it receives (command, sub-command, parameters), so
  the response stream is echoes interleaved with data.
* **Read timeout:** each host byte must arrive within ≈0.1 s (FUN_4FD6, loop count; exact time
  depends on background work). On timeout the handler silently stops (no trailer).
* **Checksum trailer (FUN_5044), `~Q` commands only:**
  `sum16 = Σ(all bytes from '~' through the last data byte, echoes included) + byte count (mod 256)`,
  sent **low byte, high byte**. (`~Q` seeds the sum with 0xCF = '~'+'Q' and count 2.)
* Bytes outside a `~` command are just echoed.
* With debug on (`~C`), unsolicited trace characters appear on TX — an emulator should keep
  debug off.

## 2. Top-level commands

| Cmd | Request | Response (after echo of `~X`) |
|---|---|---|
| `I` | `~I` | `21 49 1F 51 00 2D`, 12 serial nibbles (RAM 0x106..), 6 bytes RAM 0x296,295,294,299,298,297 [?], `'F'`, `'T'`/`'F'` (debug), 0x135,0x136,0x135,0x136 (minutes since time sync, LE, twice), 0x133,0x133 (syncs today), 0x134,0x134 (syncs total), then the 26 bytes `"(c)2007 Amb Dev, LitIrn10\0"`. 60 bytes, no checksum |
| `C` | `~C p` | `+` (p not echoed). Debug flag = bit 3 of (p − 0x20) |
| `Q` | `~Q s …` | sub-commands, §3 |
| `1` | `~1` | raw debug dump: status, all 152 city entries, then the whole 16 KB external EEPROM |
| other | | `-` |

## 3. `~Q` sub-commands

Prologue: echo `s`; if no serial number is programmed (internal EE 0–5 all 0xF) and `s ≠ 'N'`,
the PIC sends raw `_NO S/N_` and stops.

### Register space (used by R, S, I) [C]

* reg 0x00–0x5C → RAM 0x123 + reg (cleared at boot; 0x00–0x0F read-only)
* reg 0x5D–0xFF → internal data EEPROM 7…0xA9 (persistent host scratch; unused by the PIC itself)

| Reg | Meaning |
|---|---|
| 00–0B | serial number nibbles |
| 10 / 11 | time syncs today / since boot (saturating) |
| 12–13 | minutes since last time sync (LE, saturates ≈9999) |
| 14, 15 | demo/test-pattern step counters (RB4 jig) |
| 1A | **time-zone index** (see `T`) |
| 1B | receiver duty-cycle / type-enable mask (0x13E) [I] |
| 1D | options: bit0 = PIC may sleep, bit1 = scheduled receiver power-down [I], bit2 = **°C** |
| 1F | status: bits0–1 **reception quality 0–3** (the display's signal meter, see below) [C], bit2 = RC5 level, bits3–5 RAM 0x121, 0–3, meaning unknown [I], bit6 = receiver off, bit7 = RA3 mirror |
| 21 | attention mask (enables RA3 per change-flag bit) |
| 23 | change flags: b0 every 1.875 s tick, b1 reception state changed, b2 minute changed, b3 RC5 changed, b4 quality changed, b5 watched-city data updated, b6 receiver on/off changed, b7 new personal message |
| 25–29 | TMR0/TMR1 snapshots at FLEX sync + capture count (clock calibration) [I] |
| 35+3i, 36+3i | watch list i = 0…7: city index, interest mask over data types 0…6 |
| 4D+2i | watch i "types updated" bits (host clears with `I`/`S`) |

#### Reception quality (reg 0x1F bits 0–1, RAM 0x18B) [C]

The display shows this as its signal meter (seen on hardware: `~QR 1F 01` → 0x0B = 3 bars, 0x09 = 1
bar). It is not an RF measurement; it summarises the BCH results of the codewords decoded during the
last frame:

* Every codeword the PIC decodes (0x4B28) increments one of four counters, indexed by the BCH result
  in 0x293 (FUN_314C): 0x3E = clean, 0x3F = 1 bit corrected, 0x40 = 2 bits corrected,
  0x41 = uncorrectable.
* On each 1.875 s Timer1 frame tick (0x14BC, from 0x4B86) the counters set 0x18B and are cleared:
  * not tracking (0x11F.3 clear) → 0
  * any codeword with 2 corrected bits or uncorrectable → 1
  * otherwise any with 1 corrected bit → 2
  * otherwise any clean codeword → 3
  * no codewords decoded → unchanged
* 0x2C26 copies 0x18B into reg 0x1F bits 0–1 when it differs from its shadow 0x117. It then sets
  change-flag bit 1 (reg 0x23).

So **one bad codeword in a frame drops the meter to 1 for that frame**. The PIC decodes only up to the
last word it needs: block 0 alone for an empty or time-sync frame, up to ten blocks for a full weather
frame. With error-free frames the meter stays at 3. On the emulated firmware, frames that only fill
block 0 read 3, and a full frame reads 3 only between ≈−155 and +225 ppm of bit-clock error
(outside that it reads 1–2), the same margin found in the FLEX_generator_spec.md clock test. A meter
that flickers only while long weather frames are being sent therefore means bit errors late in the
frame, most likely from bit-clock error against the PIC's crystal. The firmware's bit-rate trim
corrects this (FLEX_generator_spec.md §12).

Data types for the watch list: 0 forecast record (A/D/E/F), 1 current temperature (B), 2 second
temperature (K/N), 3 city name (J) [I], 4 `H` table, 5 `G` table, 6 `I` flags.

### Sub-commands

| s | Request | Response (after echo of s) | Notes |
|---|---|---|---|
| `G` | `~QG` | Y(−2000), M, D, h, m, s, F; checksum | base clock (as broadcast, UTC-like [I]); F = 1 when 0x2C.2 clear (DST in effect [I]); all 0 if clock not set |
| `T` | `~QT` | same 7 bytes for **local** time; checksum | adds zone hours from table 0x188 indexed by reg 0x1A: 0:−4, 1:−5 DST, 2:−6 DST, 3:−7 DST, 4:−7, 5:−8 DST, 6:−9 DST, 7:−10; >7 → −5 DST; +1 h if DST-capable and DST in effect |
| `R` | `~QR a n` | echo a, n, then n register bytes; checksum | then RA3 := (0x144 & 0x146) ≠ 0 |
| `S` | `~QS a n d…` | echo a, n, each d (or current value if read-only); checksum | writes RAM or internal EE |
| `I` | `~QI a n m…` (n ≤ 16) | echo a, n, each m, then n **old** values; checksum | atomic `reg &= m`; used to acknowledge change flags (`~QI 23 01 <~bits>`) |
| `W` | `~QW c` | echo c, 56 bytes (below); checksum | city weather |
| `w` | `~Qw c` | echo c, 56 zero bytes, no checksum | stub |
| `M` | `~QM n o l` | echo n, o, l; l = 0: whole message text + 0x00; l ≠ 0: l bytes from offset o; checksum | personal message n (0 = newest of 5) |
| `A` | `~QA n mode` | echo n, mode, 7 bytes Y M D h m s DST (mode bit0 = convert to local); checksum | message timestamp |
| `N` | `~QN d0…d11 cs` | echoes; checksum | program 12-digit serial (ASCII digits, cs = 8-bit sum); refused with raw `_WP LO_` if RB3 low |
| `E` | `~QE f` | echo f; checksum | f.0: wipe internal EE 6…0x85; f.2: clear message store; f.1: reset PIC after reply |
| `X` | `~QX` | `k` | ping |
| `Q` | `~QQ t` | echo t, result lo, hi; checksum | self tests: `0` I2C EEPROM, `1` pager line RB0, `2` output shorts (RA1–RA5, RC2), `3` crystal (TMR0 vs TMR1) |

### `~QW c` payload (56 bytes) [C]

| # | Bytes | Content |
|---|---|---|
| 1 | 1 | local weekday 1 = Sun … 7 = Sat (0 = clock invalid) |
| 2 | 1 | current temperature, **T1** |
| 3 | 1 | trend: 0 none, 1 no previous value, 2 steady, 3 rising, 4 falling |
| 4 | 1 | second temperature (K/N), T1 |
| 5 | 1 | current condition code, **CM**(rec[0]) |
| 6 | 7 | day condition codes CM(rec[17+d+i]) |
| 7 | 7 | highs T2(rec[1+d+i]) [I: high] |
| 8 | 7 | lows T2(rec[9+d+i]) [I: low] |
| 9 | 25 | city name rec[25..49] |
| 10 | 1 | 0x00 |
| 11 | 1 | G q: 0xFF→0xFE, >199→0xFF, else value [I: wind speed] |
| 12 | 1 | G r: 0xFF→0, ≤15→(r>>1)+2, else 1 [I: wind direction, 8 points; 1 = calm] |
| 13 | 1 | H: 0xFF→0xFE, >19→0xFF, else value |
| 14 | 1 | bit0 = NOT bitmap 0x52B[c], bit1 = NOT bitmap 0x53E[c] |

`d` (0/1) skips "yesterday" depending on local vs. base date and the 11:00 rollover flag.

Encodings:
* **T1** (current temps, RAM value r = °F+105): 0xFF → 0x81 (no data), ≤3 → 0x80, else signed
  °F = r − 105 (or °C = (°F−32)·5/9 if reg 0x1D bit2).
* **T2** (forecast temps, v = rec byte): 0xFF → 0x81, <3 or >93 → 0x80, else t = v−3,
  °F = 2t + t/2 − 102 (°C = (t−1)·25/18 − 73).
* **CM** (condition codes): 0xFF → 0; 0–0x2F → +1; 0x30–0x5E unchanged; 0x5F–0x8F → −1; else 1.

## 4. Handshake lines [C/I]

| Line | Dir (PIC) | Behaviour |
|---|---|---|
| RA3 | out | attention/IRQ: high when (change flags 0x146 & mask 0x144) ≠ 0; brief low glitch every 1.875 s tick; cleared via `~QI`/`~QS` on reg 0x23 |
| RA4 | out | minute strobe (high for one tick after each minute rollover) |
| RA5 | out | **PIC asleep** (set before SLEEP, cleared on wake / INT2) |
| RB2 | in | host wake: falling edge → INT2 wakes PIC; PIC sleeps only while RB2 high and reg 0x1D.0 set |
| RB3 | in | write-protect for `~QN` (low = protected) |
| RB4 | in | factory/demo jig: each rising edge loads the next test pattern (fake clock 2008-07-04 etc.) |
| RB5 | out | held low through self-tests, set high after `Releasing Host` → host reset/enable [I] |
| RC5 | in | unknown level (power/battery sense?) reported in status bit2 [I] |

## 5. Boot output (raw, before the host is released)

```
\nvers: 0x002D\n
EEPROM: PASS\n
[_NO S/N_  → then serves ~ commands until a serial is programmed]
Pager:  PASS\n
Short:  PASS\n
TMR: 0xXXXX\n
Releasing Host\n          ← RB5 goes high here
```

## 6. Emulating the PIC (strategy B) — what is needed

A replacement only has to: hold RB5 low, then release it; answer `~I`, `~QG`/`~QT`, `~QR`/`~QS`/
`~QI` on the register map (at least 0x1A, 0x1D, 0x1F, 0x21, 0x23, the watch list), `~QW c` with
weather in the encodings above, `~QM`/`~QA` for messages; drive RA3 per the change-flag/mask
logic. **Which of these the display MCU actually uses, and in what order, is unknown** — a logic
capture of RC6/RC7 (+RA3, RB2, RB5) on the working clock would settle it.
