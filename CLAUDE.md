## Project Overview

ESP32-based emulator for a FLEX pager module that once received weather and time synchronization from the now-discontinued Ambient Information Network. The emulator replaces the pager module and generates FLEX frames containing information pulled from public weather APIs and NTP time synchronization.


## Electrical interface

| Radio-module pin | ESP32 pin | Direction (ESP32-centric) | Semantics |
|---|---|---|---|
| **[1]** Alarm Out | GPIO18 | output | hold **low** (high = "radio VBAT < 1.05 V", reported to the display) |
| **[2]** FSK Out 1 (FSKO1) | GPIO19 | **output** | FLEX bitstream |
| **[3]** FSK Out 2 (FSKO2) | GPIO20 | output | hold **low** (only used in 4-level modes) |
| **[4]** QC1/QC2 | Not connected | input | slicer quick-charge request; ignore |
| **[5]** VBAT | Not connected | | Radio chip 1.5v power supply |
| **[6]** FIL VAR | Not connected | input | 1 = 1600 sym/s filter; ignore |
| **[7]** VIO  | 3.3v | | I/O 3.3v supply |
| **[8]** N/C  | | | |
| **[9]** Battery Saving Control | Not connected | input | high = PIC/host wants to receive; may be used to gate transmission/power, or ignored |
| **[10]** GND | GND | | common ground required |


## Code Style

Naming conventions are adapted from [WebKit](https://webkit.org/code-style-guidelines/). The existing codebase does not follow these rules exactly, but new code should. Inconsistencies in legacy code should be fixed when the surrounding code is touched.

### Identifier naming

- **Classes, structs, namespaces, enum types**: PascalCase, with all letters of an acronym fully capitalized anywhere in the name: `HTTPRequestParser`, `RHIBufferUsageMode`, `DepthMapGenerator`. No `E`-prefix on enum types — treat them like any other type.
- **Variables and functions**: lowerCamelCase. A *leading* acronym is fully lowercased; *trailing* and *middle* acronyms keep their full capitalization. So: `urlParser`, `parseURL()`, `getHTTPResponse()`, `rhiBuffer()`.
- Use full words. The only accepted abbreviation in new code is `ptr`. Existing legacy abbreviations (`idx`, `tmp`, `buf`, `cb`, etc.) should be spelled out when the surrounding code is touched.
- Use descriptive verbs in function names.

### Members and constants

- Non-public data members are prefixed: `m_` for instance, `s_` for static. Members of a `class` should be protected or private.
- Public data members on plain-data `struct`s use bare names — no `m_` / `s_` prefix. A type with private state plus public fields should be a `class`, not a `struct`.
- Compile-time constants are prefixed `k`: `constexpr uint32_t kIterationCount = 100;`. This applies at any scope; the prefix may be omitted on function-local `constexpr` if it adds noise.
- `#define`-d constants use `UPPER_SNAKE_CASE`. Prefer `constexpr` to `#define` for any pure-value constant. `#define` is appropriate only for conditional-compilation guards (`#ifdef IS_TEGRA`) and preprocessor tricks that genuinely need it (stringification, token-pasting, source-location capture in error-checking helpers like `CHECK()` / `EGL_CHECK()`).
- Use `#pragma once` for header guards.

### Getters, setters, and booleans

- Bare-word getters for plain returns: `name()`, `cameraCount()`. **Never** `getName()` for a plain-return getter.
- The `get` prefix is reserved exclusively for the *out-argument* form: `getCameraTransform(glm::mat4& outTransform)`. Reading `getX` should always tell a reader there is an out parameter.
- Boolean getters take a boolean prefix — `is`, `did`, `has`, `can`, `should`, `was`, `will`: `isReady()`, `hasIntrinsicCalibration()`. The boolean prefix wins; the getter is `isReady()`, not `ready()`.
- Setters are prefixed `set`. The boolean prefix is *dropped* on the setter: `setReady(bool)`, not `setIsReady(bool)`. Setter and getter base names match the underlying member name (`m_isReady` ↔ `isReady()` / `setReady(bool)`).

### Enums

- Enum members use a `k`-prefix + InterCaps: `kButtonUp`, `kDepthBackendOFA`, `kBufferUsageCPUWriteOnly`.
- Prefer enums to multiple `bool` parameters, especially when the bools are related. A single `bool` with a clearly-named behavior is fine. At a call site where a literal `true`/`false` would be ambiguous, either decorate the argument (`/*flushAfterWrite=*/ true`) or refactor to an enum — use judgment.

### Function parameters

- In a *declaration* (header), a parameter name may be omitted when the type already names the parameter (`void registerProvider(ICameraProvider*);`). Names *are* required for `bool`, string, and numeric types — except when the parameter is implicit from the function name (e.g. `setMaxRetries(uint32_t)` — `maxRetries` is implicit).
- In a *definition* (cpp), parameter names are always required since the body refers to them. When the type uniquely names the parameter, the convention is the lowerCamelCase form of the type: `CameraSystem* cameraSystem`, `DepthMapGenerator* depthMapGenerator`.
- Out arguments are passed by reference, unless the argument is optional, in which case use a pointer.

### Types

- Prefer explicitly-sized integer types (`uint32_t`, `int32_t`, ...) over `unsigned int` and friends. Use `size_t`, `ptrdiff_t`, `intptr_t`, `uintptr_t` for their semantic meaning. Avoid bare `int`, `short`, `long`.
- Loop counters should match the type of what is being iterated — usually `size_t`.
- Always use `nullptr` in pointer contexts; never `NULL` or `0`.
- Mark every overriding method `override`. (Existing code is inconsistent; new code is required to use it.)
- Use `auto` with judgment. Avoid unintended copies -- prefer `const auto&` when iterating or aliasing existing values.

### `using` declarations

- In `.cpp` files: do not import names from any namespace (`std`, `boost`, `Argus`, etc.). Qualify at the point of use (`std::vector`, `boost::intrusive_ptr`, `Argus::ICaptureSession`).
- Type aliases (`using Foo = SomeLongType;`) are acceptable at `.cpp`-file scope, or inside a `class` scope in a header.
- `using namespace ...;` is never acceptable in a header.

### Files and structure

- Header and source filenames: PascalCase, matching the primary class declared in the file. Some legacy headers use lowerCamelCase or snake\_case; new files should be PascalCase.
- `struct` for plain-data aggregates, optionally with minimal logic. `class` otherwise.
- Header include order: alphabetical within groups, internal headers before system headers. Loosely enforced.
- Initialization style (brace vs paren): use judgment, match surrounding code.

## Formatting

Formatting is enforced by clang-format via `.clang-format` at the repo root.
