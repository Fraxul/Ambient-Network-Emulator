# Ambient Flurry — PIC18F25K20 (radio-side MCU) firmware analysis

Target image: `flurry_full.bin` (32 KB, PIC18F25K20, loaded in Ghidra as PIC-18:LE:24).
Supporting: `flurry_eeprom_and_config_bits.hex` (config words + internal data EEPROM).
Companion notes: `FLEX_receiver_details.md`, `Broadcast_data_format.md`, `Host_UART_protocol.md`.

Confidence tags used below: **[C]** confirmed in code, **[I]** inference, **[?]** open question.

> Tooling note: Ghidra's auto-analysis missed ~4 KB of code (0x352C–0x44E8 and 0x4714–0x4B1A are
> reached only through computed `MOVWF PCL` jump tables). A full linear-sweep listing with K20 SFR
> names was generated and used for those regions: `tools/pic18dis.py` →
> `tools/flurry_full.lst` (`python tools/pic18dis.py flurry_full.bin DFP/pic18f25k20.h out.lst`).
> Key functions are renamed in the Ghidra database (unsaved); seven record handlers in the missed
> region (`rec_accumulate_char`, `rec_B_…`, `rec_K_…`, `rec_DEF_…`, `rec_G_…`, `rec_H_…`,
> `rec_I_…`) exist only as 1-byte function stubs plus disassembly — redefine them in the GUI
> (delete + re-create) if you want decompiler output for them.

---

## 1. Big picture

The PIC is a **complete FLEX pager decoder**, not just a data pass-through:

```
 KA8515 FLEX IF chip            PIC18F25K20 (this firmware)                     Display MCU ("host")
 ───────────────────            ─────────────────────────────────────────      ────────────────────
 FSKO1 ─► RB0/INT0 ─┐  Timer2 3200 Hz sampler + INT0 edge clock recovery
 FSKO2 ─► RB1 ──────┘  ─► FLEX sync/FIW ─► block de-interleave ─► BCH(31,21)
 FIL VAR ◄─ RC2          ─► BIW/address/vector parse ─► alphanumeric chars
 (power/QC ◄─ RA1/RA2 [I])   ─► "~"-record parser ─► per-city weather + clock
                             ─► 24AA128 I2C EEPROM cache (152 cities)           UART 115200 [C]
                             ─► host command server on UART  ◄──────────────►   (RC6/RC7)
                                 + GPIO attention lines (RA3/RA4/RA5, RB2, RB5) [I]
```

* **Radio interface:** the radio module only demodulates; the PIC samples the 2-bit 4-level-FSK
  output (FSKO1/FSKO2) and does *all* FLEX processing in software: sync detection for all four
  FLEX modes, frame-info word, block de-interleaving, BCH(31,21) 2-bit error correction, FLEX
  checksums, address/vector decoding, alphanumeric character unpacking, message signature check.
* **Addressing:** the device listens to **two hard-coded FLEX long addresses** (shared by every
  Flurry; not per-city, not per-unit):
  * data/broadcast address — codewords `0x00296E`, `0x1FFFDA` → weather + time records
  * personal-message address — codewords `0x0012A1`, `0x1FFFD9` → text messages, filtered by a
    12-digit per-unit device ID that is carried *inside* the message text.
* **Payload:** FLEX alphanumeric messages carrying `~`-framed, printable "base-94" records
  (value = char − 0x20), each with a mod-94 checksum char.
* **Time sync:** date + hour come from a `!T` record; **minutes/seconds come from the FLEX
  cycle/frame number** of the frame the record arrived in (FLEX is GPS-aligned: cycle 0 frame 0 =
  top of the hour). The 1.875 s FLEX frame period is also the PIC's clock tick (Timer1 on the
  32.768 kHz crystal).
* **Storage:** per-city weather (152 cities × 64-byte slots) and up to 5 personal messages are
  cached in the 24AA128.
* **Display link:** the display MCU talks to this PIC over the **UART** using a `~`-prefixed
  command protocol (`~I`, `~C`, `~Q…`, `~1`) — see `Host_UART_protocol.md`.

This gives two viable replacement strategies (section 9):
**(A)** keep the PIC, feed it a synthesized FLEX baseband on RB0/RB1; or
**(B)** replace/emulate the PIC towards the display MCU on the UART.

---

## 2. Hardware / peripheral setup (from reset code @ 0x73CE) [C]

| Item | Setting | Meaning |
|---|---|---|
| Config | CONFIG1H=0x02 (HS), WDT off, MCLR on, PBADEN=0, CCP2MX→RB3, LVP off, code blocks 0–1 protected, data EEPROM unprotected | Fosc = 9.8304 MHz, no PLL |
| UART | SPBRG=20, BRGH=1, BAUDCON.BRG16=1, TXSTA=0xA6, RCSTA=0x90 | 9.8304 MHz/(4·21) = **117 029 baud ≈ 115200 (+1.6 %)**, 8N1 |
| MSSP | SSPCON1=0x28, SSPADD=0x18, SSPSTAT.SMP=1 | I2C master, 98.3 kHz → 24AA128 |
| Timer2 | T2CON=0x06 (1:16, on), PR2=0x2F | 9.8304 MHz/4/16/48 = **3200 Hz** sample tick (high-priority ISR) |
| Timer1 | T1CON=0x0F (ext. 32.768 kHz osc, async, on); ISR adds 0x1000 | period = 0xF000 ticks = **1.875 s = one FLEX frame** (low-priority ISR) |
| Timer0 | T0CON=0x88 (16-bit, 1:1, Fosc/4) | free-running; latched at FIW for diagnostics |
| TRISA | 0x01 | RA0 input; RA1–RA7 outputs |
| TRISB | 0xDF | RB5 output; RB0–4,6,7 inputs |
| TRISC | 0xA3 | RC0/RC1 (T1OSC), RC5, RC7 inputs; RC2, RC3, RC4, RC6 outputs |
| Interrupts | INT0 (RB0, rising) high prio; TMR2 high; TMR1 low; INT2 (RB2, falling) low; RB-change on RB4 (IOCB.4) low | |

### Pin roles

| Pin | Dir | Role | Conf. |
|---|---|---|---|
| RB0/INT0 | in | FSKO1 — sampled every symbol; edges re-phase the symbol clock | [C] |
| RB1 | in | FSKO2 — second bit of 4-level symbols (sampled only, no interrupt) | [C] |
| RC2 | out | FIL VAR: **1 = 1600 sym/s filter** (search/sync), **0 = 3200 sym/s** (set after a 3200-baud sync) | [C] |
| RA2 | out | radio **QC1/QC2** (quick charge-discharge of the data slicer, high = on): high while searching for sync (fast slicer settling), low once sync-1 is found, high again after the FIW; low on sleep | [C, traced] |
| RA1 | out | radio **Battery Saving Control** (high = normal, low = battery save): high while receiving, low before SLEEP | [C, traced] |
| RA3 | out | attention/IRQ to host: high when (change flags & host mask) ≠ 0 | [C] |
| RA4 | out | minute strobe (high for one 1.875 s tick after each minute rollover) | [C] |
| RA5 | out | "PIC asleep" indicator: set before SLEEP, cleared on wake/INT2 | [C] |
| RB2/INT2 | in | host wake: falling edge wakes the PIC; PIC only SLEEPs while RB2 is high | [C] |
| RB3 | in | write-protect for serial-number programming (`~QN`) | [C] |
| RB4 | in | factory/demo jig: each rising edge loads the next built-in test pattern | [C] |
| RB5 | out | held low at boot, driven high after printing "Releasing Host" → host reset/enable | [I] |
| RC5 | in | radio **Alarm Out** (high when the radio's VCC < 1.05 V): sampled each tick into 0x2C.6, reported to the host as status bit 2 + change flag bit 3 (probably shown as "low battery") | [C, traced] |
| RC3/RC4 | — | I2C SCL/SDA to 24AA128 | [C] |
| RC6/RC7 | — | UART TX/RX (host link + debug output) | [C] |

Hardware tracing (2026-12-01): J4 is an unpopulated programming/debug footprint, not a
board-to-board link; the display MCU sits on the back of the same PCB, under the LCD. RA3, RA4,
RB2, RB4 and RB5 could not be traced (assumed to go to the display MCU); RB4 has a 10 k
pull-down, RB5 a 10 k series resistor. UART traffic snooped on J4 matches the parser analysis.
Decision: emulate the pager module (drive RB0/RB1 with synthesized FLEX, hold RC5 low) — see
`FLEX_generator_spec.md`.

---

## 3. Interrupts and the receive engine

Vectors: reset → `GOTO 0x73CE`; high → `0x00C6`; low → `0x0018` (C-compiler context save).

High priority (`0x00C6`):
* **INT0 (RB0 edge) → 0x0BF2**: digital PLL. In search mode it resets TMR2 to half a symbol
  period on every edge (centre sampling). During sync-2 it accumulates TMR2 phase samples
  (0x2D0/0x2D1 sum, 0x2D2 count) for an averaged phase correction.
* **TMR2 (3200 Hz) → 0x0B20 → 0x0B2E**: samples `!RB0` → bit A (0x5F0) and `!RB1` → bit B
  (0x5F1), divides by 0x2CE (2 = 1600 sym/s, 1 = 3200 sym/s), and runs a 4-state receiver:

| 0x2CD | Handler | Job |
|---|---|---|
| 0 | 0x06AC | bit-serial search for FLEX sync-1 (32-bit window, both polarities) |
| 1 | 0x08C2 | collect remainder of sync-1 + 32-bit FIW (0x18E–0x191); re-phase Timer1 |
| 2 | 0x1E46 | sync-2 (25 ms): average INT0 phase, trim TMR2 |
| 3 | 0x0ABE | data: push bits into the de-interleaver (0x099C) |

Low priority (`0x0018`):
* **TMR1 → 0x05F6**: frame tick (1.875 s); sets 0x112 bits 0/1, counts 0x116.
* **INT2 (RB2) → 0x063C**: clears RA5.
* **RB change → 0x0622**: if RB4 high, sets 0x11F.0 and waits for release.

Details of sync words, FIW, de-interleaving, BCH and address/vector handling are in
`FLEX_receiver_details.md`.

---

## 4. FLEX layer summary [C]

* Sync-1 recognised for all FLEX speeds (A-word = 16-bit code + 0xA6C6, matched either way):

| A code | ~A code | Mode (FLEX bps / levels / symbol rate) | 0x192 bits |
|---|---|---|---|
| 0x870C | 0x78F3 | 1600 bps, 2-level, 1600 sym/s | — |
| 0xB068 | 0x4F97 | 3200 bps, 4-level, 1600 sym/s | 0x20 |
| 0x7B18 | 0x84E7 | 3200 bps, 2-level, 3200 sym/s | 0x10 |
| 0xDEA0 | 0x215F | 6400 bps, 4-level, 3200 sym/s | 0x30 |
| 0x34DF | 0xCB20 | flagged (0x11F.2) but not decoded | — |

* FIW: BCH-checked (≤1 corrected bit) and FLEX-checksummed; cycle = bits 4–7 → 0x18C,
  frame = bits 8–14 → 0x18D. Between FIWs the PIC increments frame/cycle itself.
* Frame = 11 blocks × 8 codewords per phase; up to 4 phases de-interleaved into two ping-pong
  128-byte buffers (0x193/0x213). BCH(31,21) correction of ≤2 bits using GF(32) tables
  (0x01F2…), 4-bit FLEX checksum on BIW/FIW.
* BIW: address-field start = bits 8–9 + 1, vector-field start = bits 10–15.
* Each frame, if no wanted address is found in any phase, reception stops early (power save).
  There is **no fixed "home frame"**: the receiver wakes for every frame.
* Address match → long-address state machine → vector word (start word 7 bits, length 7 bits)
  → FLEX alphanumeric header (K checksum, C continuation, F fragment) → 7-bit chars, 3 per word →
  FLEX message signature (7-bit, ~sum) verified at end of message.

### Capcodes

| Purpose | Address word 1 | Address word 2 | Capcode (long-address formula `aw1 + ((aw2^0x1FFFFF)<<15) + 0x1F9000`) |
|---|---|---|---|
| Broadcast data (weather, time) | 0x00296E | 0x1FFFDA | **3291502** |
| Personal messages | 0x0012A1 | 0x1FFFD9 | **3318433** |

(The formula is the one in multimon-ng's source, where it is commented out — current
multimon-ng ignores long addresses, so these capcodes would not show up correctly there.)

The raw codeword values are what matter when generating a signal; the decimal capcodes are only
for comparing against PDW/multimon-ng logs.

---

## 5. Message parsing

FLEX characters for the **broadcast** address go to the parser at 0x3F94; characters for the
**personal** address go to the parser at 0x4298 (selected in 0x445C by the matching receiver).

### 5.1 Generic broadcast record framing [C]

```
 '~'  T  X1 X2   body[N]   [cks]
       └ header ┘
```
* All payload characters are printable; each stores as `v = char − 0x20` (0…93, base 94).
* Header: `T` = record type char (`type = T − 0x3E`, valid 3…15, plus `N`→13, `V`→15);
  `X1 X2` → `n = v(X1)·94 + v(X2)`; `n & 7` = day-of-week the data applies to, `n >> 3` =
  record index (city number, 0…151) [I].
  Records are ignored until the clock has been set, and the day-of-week must be today or
  yesterday (otherwise error 0x57).
* Body: N chars (6…30 depending on type) followed by a checksum char
  `cks = 0x20 + ((Σ raw body chars) mod 256) mod 94`. Any char ≤ 0x1F (= a BCH-uncorrectable
  word) invalidates the record.
* Weather record types and field meanings: see `Broadcast_data_format.md`.

### 5.2 Time-sync record `!T` [C]

Recognised in idle state 0 as the two chars `!T`, followed by 12 chars `v[0..11]` (no `~`
header, no mod-94 checksum, its own 12-bit checksum):

| Idx | Meaning | Valid range |
|---|---|---|
| v0 | minute-of-hour at which the record was composed | 0–59 |
| v1 | max. allowed age in minutes (reject if older) | 0–93 |
| v2 | flags: bit0=keep 0x2C.1, bit1=keep 0x2C.2, bit2→0x2C.1 [?], bit3→0x2C.2 (**bit3 = 0 → DST in effect**: local time gets +1 h in DST-capable zones) | |
| v3 | ignored (≤25 check only) | |
| v4 | sub-minute correction in 1/64-min units → 0x3B (stored only if ≤63) | 0–63 |
| v5 | minute offset → 0x3C (stored only if ≤59) | 0–59 |
| v6 | year − 2005 (0x5D = "don't change") | 0–92 |
| v7 | day of month | 1–31 |
| v8 | month | 1–12 |
| v9 | hour (0–23; 24 accepted) | 0–24 |
| v10 | checksum high: `S >> 6` | |
| v11 | checksum low: `S & 0x3F`, where `S = (v0+…+v9) mod 4096` | |

Processing (0x3B38): `age = (cycle·4 + frame/32) − v0` (mod 60, wrapping adds an hour);
reject if `age > v1`. Then

```
time (1/64-min units, 12-h) = (hour mod 12)·3840 + cycle·256 + frame·2
                              [+3840 if the minute wrapped] + v4 + v5·64 ;  PM = hour ≥ 12
```
i.e. **only the hour/date come from the payload; minutes and seconds are taken from the FLEX
cycle and frame number**. This "base" clock is zone-independent: the PIC converts it to local
time for the display using a host-set zone index (table at 0x188: −4, −5, −6, −7, −7 (no DST),
−8, −9, −10 h) plus the DST flag, so the `!T` hour/date should be **UTC** [I: inferred from the
zone table; all offsets are whole hours west of UTC]. A replacement transmitter must therefore emit frames whose
cycle/frame numbers match real time (cycle = minute/4, frame = (seconds within the 4-minute
cycle)/1.875 s).

Clock variables: 0x2E/0x2F (time in 1/64 min within 12 h, +2 every frame), 0x30.0 PM,
0x31 day, 0x32 month (0 = clock invalid), 0x33 year−2000, 0x3FA weekday (0=Sun…6=Sat [I]),
0x135/0x136 minutes since last sync (saturates at 9999).

### 5.3 Personal messages [C]

Characters for address `0x0012A1/0x1FFFD9`:

```
 '~' 'A' D1…D12 cks  text…
```
* `D1…D12` = ASCII digits of the target unit's device ID; compared with the 12 nibbles of
  internal data-EEPROM bytes 0–5 (your unit: `19 10 00 49 64 71` → **191000496471**).
  If the ID nibbles are all 0xF (blank), personal messages are disabled (0x2C.5).
* `cks = 0x20 + ((Σ raw chars '~','A',D1…D12) mod 256) mod 94`.
* Text: up to 134 chars; trailing spaces trimmed; FLEX signature must be good.
* Stored with a timestamp (year, month, day, hour, minute, second, DST flag, length) into one of
  5 rotating slots in the 24AA128 (base 0x2F00, 192 bytes per slot [I]; slot pointer kept at
  0x32C0 [I]).
* The firmware also contains multi-recipient logic (`'A'+k`), but any second char other than
  `A` aborts the message, so only single-recipient messages work.

---

## 6. Storage (24AA128) [C/I]

| Region | Content |
|---|---|
| 0x0000–0x25FF | 152 city slots × 64 bytes; 52 bytes used (RAM image 0x042–0x075) |
| 0x2CC0–0x2DEF | `G` record pair per city (2 bytes) — erased at power-up |
| 0x2E40–0x2ED7 | `H` record value per city — erased at power-up |
| 0x2F00–0x33BF | 5 personal-message slots [I] |
| 0x32C0 | personal-message slot index [I] |

On power-up the firmware wipes the per-city RAM arrays and bitmaps (0x3FB[152], 0x493[152],
0x384, 0x52B, 0x53E) and rewrites the city slots, so the clock always starts with "no data"
until fresh broadcasts arrive. Record layout: `Broadcast_data_format.md`.

Internal data EEPROM: bytes 0–5 = device ID (12 BCD nibbles); byte 6 ≠ 0 → clear personal
messages at boot; bytes 0x10–0x2A = other settings [?] (see `Host_UART_protocol.md`).

---

## 7. Debug output

The UART also carries plain-text diagnostics:
* Boot: `vers: 0x..` banner, `EEPROM: `, `Pager:  `, `Short:  ` self-test results, `TMR: 0x..`,
  `Releasing Host`.
* With debug enabled (`~C` with bit 3 set → 0x2C.7): single-character trace codes
  (`s`,`x`,`Z`,`[`,`]`,`z`,`N`,`K`,`v`,`u`,`)`,`e`,`H`, `^`/`` ` `` = sync found, …) and
  `<code>#ERR<hex>` error lines (FUN_04EE; last 4 errors kept at 0x14E–0x151).
Strings `CITY: %u, DEBUG: %u`, `Personal Msg Debug: %u` and the example personal message are
present but appear unused.

---

## 8. Open questions for the hardware

1. Where do RA1, RA2, RA3, RA4, RA5, RB2, RB3, RB4, RB5 and RC5 go (radio, display MCU,
   buttons)? In particular: is J4 the PIC↔display link, and is the display MCU's UART on
   RC6/RC7?
2. Confirm KA8515 pin mapping for RA1/RA2 (BS/QC) and the FSKO polarity (firmware samples
   `!RB0`/`!RB1`).
3. A logic capture of the UART between the boards while the clock runs would confirm the host
   command sequence quickly.

---

## 9. Replacement strategies

### (A) Keep the PIC, replace the radio with a FLEX baseband generator  ← chosen

**Implemented as a reference and validated on the emulated firmware — see
`FLEX_generator_spec.md`.** The outline below is the original plan.
An MCU (e.g. ESP32 with Wi-Fi/NTP) drives RB0 (and RB1 = constant for 2-level) with a
**FLEX 1600 bps / 2-level** bitstream, i.e. NRZ at 1600 baud on RB0:
1. Continuous frames, 1.875 s each, with **cycle/frame numbers aligned to wall-clock time**
   (cycle 0 frame 0 at hh:00:00). Ideally transmit every frame (empty frames have a BIW whose
   address field is empty / idle codewords).
2. Each frame: bit-sync (alternating), sync-1 (A word, 16-bit B word, inverted A word), FIW
   (cycle, frame, BCH + checksum), sync-2 (25 ms), then 11 interleaved blocks of 8
   BCH(31,21)+parity codewords. Exact bit-level layout and polarity: `FLEX_receiver_details.md`.
3. Send a **long-address alphanumeric message** to `0x00296E/0x1FFFDA` containing a `!T`
   record with the current date and hour (and v0 = current minute, v1 = a few minutes), and
   `~`-records with weather for the selected city index.
4. Personal messages: long address `0x0012A1/0x1FFFD9`, text `~A<deviceID><cks><text>`.
5. Bit polarity: the firmware decodes data bits as `D = NOT RB0`. In D-space the frame must
   start with `0x78F3_5939` (A word, MSB first) and later `0x870C_A6C6` (~A). With debug enabled
   the PIC prints `^` when it locks with the correct polarity and `` ` `` when it locked on the
   inverted pattern (data will then be garbage) — a convenient polarity check.

The generator's output can be validated without the clock by feeding it to multimon-ng/PDW,
and on the clock by enabling debug (`~C` + byte with bit 3) and watching the trace characters.

### (B) Replace or emulate the PIC
Speak the UART host protocol directly to the display MCU (needs the full `~Q` command
semantics — see `Host_UART_protocol.md`), or write new PIC firmware that fetches data from a
Wi-Fi coprocessor and answers the same commands. More work, and it relies on correctly
reproducing every host query, but it removes FLEX entirely.
