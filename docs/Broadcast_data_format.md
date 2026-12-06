# Flurry broadcast data records (FLEX long address 0x00296E / 0x1FFFDA)

Parser entry 0x3F94 (char-by-char from the FLEX alphanumeric decoder). **[C]** = read from code,
**[I]** = inference. Field *meanings* (temperature, wind…) are partly inferred from encodings and
from how the host-response code formats them; the *bit layouts* are confirmed.

## 1. Character conventions [C]

* Every payload char is printable; it is stored as `v = char − 0x20` (0…93).
* Bodies of most types are read as a **bitstream**: each char contributes its low **6 bits**
  (bits 5…0, MSB first; FUN_15CA). Bit 6 of v is ignored, so a 6-bit value x can be sent as
  `chr(0x20 + x)` (x = 0…63).
* Some fields use the raw value v (0…93) instead (noted below).
* Body checksum char: `0x20 + ((Σ raw body chars) mod 256) mod 94` (raw chars, before −0x20).
  Any char ≤ 0x1F inside a body (BCH-failed word, control char) invalidates it.
* A bad checksum discards the body **but still advances the city pointer**, so later bodies stay
  aligned.

## 2. Framing [C]

```
~ T X1 X2  body  [body body …]  ~ T' X1' X2'  body …   ( ~ also flushes a short final body )
```

* `~` resets the parser and expects a 3-char header.
* Header: `T` = type; `n = v(X1)*94 + v(X2)`; **first city index = n >> 3**, **day-of-week tag
  = n & 7** (must equal today's or yesterday's weekday, else the whole header is rejected).
* After a body completes, the state is kept: **any number of bodies of the same type can follow
  back-to-back**, each advancing the city pointer by the number of cities it covers.
* A `~` arriving with a partially filled body treats the last received char as that body's
  checksum and processes the shortened body (types B, K, G, H, I always; D/E/F only at certain
  lengths; A, C, J, V partial bodies are dropped). This is how a sender ends a list that does not
  fill a whole body.
* `!T` (outside a header, in idle state) starts the 12-char time record — see
  `Flurry_PIC_analysis.md` §5.2. Header type `L` also routes to the time-record handler.
* Records are ignored until the clock is valid (month ≠ 0), so **send `!T` first**.
* End of the FLEX message also flushes (0x279E → 0x2314) and runs the completeness check (§5).

### Day slot (header weekday vs. the PIC's 11:00 rollover) [C]

The per-city day arrays roll over at 11:00 local time (record day 0 = *yesterday* before 11:00,
*today* after 11:00). The header weekday tells the PIC which day message-day 0 is:

| header weekday | before 11:00 | after 11:00 |
|---|---|---|
| today | message day d → record day d+1 (last day dropped) | aligned |
| yesterday | aligned | message day d → record day d−1 (message day 0 dropped) |

Only types A, D, E, F use this alignment.

## 3. Record types [C]

| Hdr char | State | Body chars (+cks) | Cities per body | Content |
|---|---|---|---|---|
| `A` | 3 | 30 | 1 | full 8-day forecast + current temp + current code for one city |
| `B` | 4 | 30 | 22 | current temperature (8 bits each), with rising/falling trend |
| `C` | 5 | 30 | 22 | current condition code (8 bits each) → rec[0] |
| `D` | 6 | 27 | 2 | 4 days of forecast per city |
| `E` | 7 | 27 | 4 | 2 days of forecast per city |
| `F` | 8 | 27 | 8 | 1 day of forecast per city |
| `G` | 9 | 30 | 15 | 12-bit value per city → (q, r) pair, EEPROM 0x2CC0 [I: wind speed/direction] |
| `H` | 10 | 30 | 36 | 5-bit value per city (0–21) → EEPROM 0x2E40 [I: e.g. UV/other index] |
| `I` | 11 | 30 | 45 | two 2-bit flags per city → bitmaps 0x52B / 0x53E |
| `J` | 12 | 25 | 1 | city name, 25 ASCII chars → rec[25..49] |
| `K` / `N` | 13 | 30 | 22 | second temperature per city (8 bits) → RAM 0x493[] [I: meaning unknown] |
| `V` / `M` | 15 | 6 | — | broadcast manifest: which types are present + expiry hour |

### A — one city, full forecast (handler 0x37F6)
* chars 0–15: 8 pairs (one per day d = 0…7): 1st char v → **rec[9+d]**, 2nd char v →
  **rec[1+d]** (raw v, 0…93; temperature code, §4).
* then bitstream starting at char 16:
  * 8 bits → current temperature (RAM 0x3FB[city], with trend),
  * 8 bits → **rec[0]** (current condition code),
  * 8 × 8 bits → **rec[17+d]** (daily condition code).
* Requires city ≤ 151; sets rec[51].0 (has data); writes the city slot to EEPROM.

### B — current temperatures (FUN_19F4)
22 × 8-bit values for consecutive cities → `FUN_18CC` → RAM 0x3FB[city] and 2-bit trend in
bitmap 0x384 (new > old → rising, < → falling, = → steady, unknown if either is invalid).

### C — current condition codes (0x39C2)
22 × 8 bits → rec[0] of consecutive cities (EEPROM read-modify-write, sets rec[51].0).

### D / E / F — partial forecasts (FUN_1C08)
`N` cities × `E` days (D: 2×4, E: 4×2, F: 8×1):
* part 1: for each city, E char pairs → rec[9+k] / rec[1+k] (as in A);
* part 2: bitstream after all pairs: for each city, E × 8 bits → rec[17+k].
The first day index follows the day-slot rule above.

### G — 12 bits per city (FUN_2000)
`q = v / 18`, `r = v % 18`. `q ≤ 201` → EE[0x2CC0+2c] = q; `r ≠ 17` → EE[0x2CC0+2c+1] = r.
(q ≥ 202 or r = 17 mean "leave unchanged".) Host output maps r ≤ 15 → (r>>1)+2, r = 16 → 1.
[I] q = wind speed, r = wind direction in 16 compass points, 16 = calm/variable.

### H — 5 bits per city (FUN_213E)
v ≤ 21 → EE[0x2E40+c] = v (22…31 = unchanged).

### I — 2 + 2 bits per city (FUN_2236)
first 2 bits a: a ≤ 1 → bit c of bitmap 0x52B = a; next 2 bits b: b ≤ 1 → bit c of 0x53E = b
(2/3 = unchanged). The host is sent the inverse of these bits. Meaning unknown.

### J — city name (0x3A60)
25 chars → rec[25..49] stored as ASCII (v + 0x20), rec[50] = 0.

### K / N — second temperature (FUN_1A9A)
Like B but stored to RAM 0x493[city], no trend.

### V / M — manifest (0x3EB6)
Bitstream: 5 bits must equal 1 (version?); 5 bits = expiry hour (0–23) → 0x552; 24-bit mask
→ 0x553..0x555. Mask bit i = "record type with state number i is part of this broadcast".
After a message ends, if every announced type (and enabled by the host's mask 0x13E) has been
received for all 152 cities (counters 0x374[type] ≥ 152), the PIC sets 0x112.5 ("data set
complete", trace `Z`). The manifest is cleared when the hour reaches 0x552.
Note: D/E/F have no counters, so they must not be announced in the mask.

## 4. Value encodings (from the host-response code) [C/I]

* **Temperatures in city record (rec[1..16])**: valid 3…93, otherwise "no data".
  `t = v − 3`, `°F = 2t + t/2 − 102` (≈2.5 °F steps, −102…+123 °F). [I] rec[1+d] = daily high,
  rec[9+d] = daily low (the built-in test pattern writes high = low + 10).
* **Current temperature (RAM 0x3FB[], 0x493[])**: 8-bit `°F + 105`; 0xFF = none, ≤3 = invalid.
* **Condition codes (rec[0], rec[17+d])**: 8-bit; the host mapping treats 0xFF as none and
  0…143 as codes [I: icon/condition index].

## 5. Storage summary

| Location | Content |
|---|---|
| EEPROM `city*64`, 52 bytes | rec[0] current code; rec[1..8] day highs [I]; rec[9..16] day lows [I]; rec[17..24] day codes; rec[25..49] name; rec[50]=0; rec[51].0 = has data |
| EEPROM 0x2CC0 + 2·city | G pair (q, r) |
| EEPROM 0x2E40 + city | H value |
| RAM 0x3FB[152] | current temperature (°F+105) |
| RAM 0x384 (38 bytes) | 2-bit trend per city |
| RAM 0x493[152] | K/N temperature |
| RAM 0x52B / 0x53E | I flags |
| RAM 0x2DC[152], 0x374[16] | per-city "types received" bitmask, per-type counters |

At 11:00 each day the forecast arrays shift down one day (rec[1..7]←[2..8] etc.; new last day
= invalid). At power-up all of this is cleared.

## 6. Minimal sender plan [I]

To light up one city (index `c`, 0–151) — e.g. the one selected on the clock:
1. Frame-aligned `!T` record (date + hour).
2. `~A` + header(c, today's weekday) + 30-char body + checksum: 8 high/low pairs, current
   temperature, current code, 8 day codes.
3. Optionally `~J` with the city name, `~G`/`~H`/`~I` for the extra fields.

Which city index corresponds to which city on the clock's menu is defined by the display MCU
(the PIC only stores slots); test by sending distinct temperatures to several indices.
