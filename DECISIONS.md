# Design Decisions

This document records every non-obvious choice made during the implementation so a
reviewer can understand *why* things are the way they are without having to infer
intent from the code alone. Items are ordered by the phase in which they arose.

---

## Phase 1 — Bug Review

### D1.1 — Scope of the review

[REVIEW.md](part1_bug_review/REVIEW.md) covers only bugs that have an observable
consequence (crash, data corruption, resource leak, convention violation that would
fail a code review). It does not list every style nit that `clang-tidy` might
flag. This keeps the document actionable rather than exhaustive.

### D1.2 — Applying fixes to `temperature_sensor.c`

Every finding in [REVIEW.md](part1_bug_review/REVIEW.md) was also corrected in
[temperature_sensor.c](part1_bug_review/temperature_sensor.c), with an inline
`/* fix(<ID>): ... */` marker. This lets a reviewer `grep 'fix('` to confirm
one-to-one traceability between report and code. The file was committed in atomic
patches (one or two findings per commit) so the history is bisectable.

---

## Phase 2 — ALS3000 Driver

### D2.1 — `goto init_fail` rollback pattern

[`ambientLightInit`](part2_new_component/ambient_light.c#L217) uses a forward
[`goto init_fail`](part2_new_component/ambient_light.c#L280) at every early-exit
point rather than nested `if/else` or multiple return paths. This is the canonical
ESP-IDF pattern for init functions (seen throughout `esp_wifi`, `esp_bt`, and the
reference [`door_sensor`](reference/door_sensor.c#L112)). It keeps the cleanup
code in one place, avoids repeating teardown logic, and is explicitly permitted by
the [coding rules §"Goto Statement"](coding_rules/README_C_code_rules.md#L284)
("use goto only for error-handling cleanup").

The rollback order is the reverse of the happy path: the GPIO/ISR is undone (it
was the first side effect after the semaphore was created), and then the semaphore
handle is zeroed. The I2C bus and the sensor register state are not restored on
failure because (a) without a working bus we cannot reliably command the device
back to standby, and (b) the caller is expected to power-cycle the hardware on
init failure per [SPEC §9](part2_new_component/SPEC.md#L77).

### D2.2 — Little-endian byte order for threshold registers

[SPEC §"I2C Register Map"](part2_new_component/SPEC.md#L25) says the
THRESHOLD_HIGH and THRESHOLD_LOW registers are 16-bit values in **little-endian**
order (low byte at the lower address). The helper
[`s_writeReg16LE`](part2_new_component/ambient_light.c#L109) encodes this as
`{reg, (uint8_t)(val & 0xFF), (uint8_t)(val >> 8)}`. The test
[`testAmbientLightSetThreshold`](part3_unit_tests/main/main.c#L381) verifies the
exact wire bytes for `0xBEEF` → `{0xEF, 0xBE}` to confirm the byte order is not
accidentally swapped.

### D2.3 — INT_STATUS read during init

[SPEC §"Initialization sequence"](part2_new_component/SPEC.md#L77) step 8 says to
read `INT_STATUS` after arming the threshold. This clears any alert that was
latched on the ALERT pin while the device was being configured, preventing the ISR
from firing immediately after `gpio_isr_handler_add`. Without this step the
semaphore could be given before the task is created, causing the first alert to be
lost or processed out of order.

### D2.4 — Inline TU-local portMUX stub for unit tests

The Linux preview FreeRTOS port does not expose `portMUX_TYPE` /
`portENTER_CRITICAL` — they are an Espressif Xtensa extension. Defining them
globally in the force-included
[`unit_tests_definitions.h`](test_support/unit_tests_definitions.h) breaks
ESP-IDF's own components, because `<freertos/portable.h>` uses
`#ifndef portENTER_CRITICAL` as the guard to pull in `<freertos/portmacro.h>`.

The stub block is therefore placed **inside each driver TU**
([temperature_sensor.c#L27](part1_bug_review/temperature_sensor.c#L27),
[ambient_light.c#L27](part2_new_component/ambient_light.c#L27)), gated on
`#ifdef PROJECT_UNIT_TESTS && #ifndef portENTER_CRITICAL`. On target the block is
compiled away. The same pattern is duplicated verbatim in both files so each TU is
self-contained; no shared header is involved.

### D2.5 — `s_isDataReady` / `s_uwLastReading` marked `volatile`

Both fields ([ambient_light.c#L79](part2_new_component/ambient_light.c#L79)) are
written by the processing task and read by
[`ambientLightRead`](part2_new_component/ambient_light.c#L288) on an arbitrary
caller core. `volatile` prevents the compiler from caching either value in a
register across the critical-section boundary. The `portMUX` spinlock handles
mutual exclusion; `volatile` handles the visibility ordering guarantee on the
Xtensa SMP model.

### D2.6 — Static semaphore allocation

[`xSemaphoreCreateBinaryStatic`](part2_new_component/ambient_light.c#L221) is used
instead of the dynamic variant. This matches the reference
[`door_sensor`](reference/door_sensor.c#L114) and avoids heap fragmentation in an
embedded context where the semaphore lifetime equals the component lifetime. The
static storage (`StaticSemaphore_t s_sSemaphoreBuffer`) lives at file scope
alongside the handle.

---

## Phase 3 — Unit Tests

### D3.1 — `_StubWithCallback` recorder pattern for buffer assertions

The `hw_i2c` CMock plugin list
([mock_config.yaml](test_support/mocks/hw_i2c/mock/mock_config.yaml)) does not
include the `array` plugin, so CMock cannot automatically match pointer arguments
by value. Buffer assertions are therefore implemented with the
`_StubWithCallback` recorder pattern:

- **Writes:** a `I2cWriteRecord_t` ring
  ([`s_pI2cWrites[16]`](part3_unit_tests/main/main.c#L73)) is populated by
  [`s_cbI2cWriteRecord`](part3_unit_tests/main/main.c#L141), installed via
  `i2cWrite_StubWithCallback`. Each test asserts the captured records after the
  call under test.
- **Reads:** a `I2cReadResp_t` queue
  ([`s_pI2cReads[8]`](part3_unit_tests/main/main.c#L86)) is pre-populated by each
  test; [`s_cbI2cReadFromQueue`](part3_unit_tests/main/main.c#L155) verifies the
  expected register address and byte count, `memcpy`s the queued data into the
  output buffer, and returns the queued error code.

This is more explicit than `_ExpectWithArray` would be: the test sets up the full
conversation and the stub validates it in one place.

### D3.2 — Mock re-init in `setUp` / `Verify+Destroy` in `tearDown`

CMock's `_Expect`, `_Ignore`, and `_Stub` registrations persist across tests unless
the mock module is explicitly reset. Without re-init, a previous test's
`i2cWrite_IgnoreAndReturn(ESP_OK)` overwrites the next test's
`i2cWrite_ExpectAnyArgsAndReturn(ESP_FAIL)`, causing phantom successes and
confusing `called more times than queued` failures. The fix is to call
`Mock<X>_Init()` in [`setUp`](part3_unit_tests/main/main.c#L104) and
`Mock<X>_Verify() + Mock<X>_Destroy()` in
[`tearDown`](part3_unit_tests/main/main.c#L126) for every mock module used
(`gpio`, `queue`, `task`, `hw_i2c`).

### D3.3 — Task runs once under `PROJECT_UNIT_TESTS`

The task loop is gated
([ambient_light.c#L164](part2_new_component/ambient_light.c#L164)):
```c
#ifdef PROJECT_UNIT_TESTS
    bool isInfiniteLoop = false;
#else
    bool isInfiniteLoop = true;
#endif
```
When the flag is set the `do { … } while (isInfiniteLoop)` body executes exactly
once and the task calls `vTaskDelete(NULL)`. Tests drive the task by calling the
captured `pTaskCode` function pointer directly; the single-pass guarantee means
a test never blocks or spins.

### D3.4 — `--coverage` scoped to the `main` component only

The `--coverage` compile and link flags are added only in
[`part3_unit_tests/main/CMakeLists.txt`](part3_unit_tests/main/CMakeLists.txt),
not globally. This avoids instrumenting the CMock/Unity support code, which would
inflate the denominator and obscure coverage for the code we actually care about
([`ambient_light.c`](part2_new_component/ambient_light.c)).

### D3.5 — gcov toolchain on macOS

macOS ships `xcrun llvm-cov gcov` as part of the Command Line Tools; no additional
install (`lcov`, `gcovr`) is needed. The coverage script
([`coverage.sh`](part3_unit_tests/coverage.sh)) detects `xcrun` and falls back to
a plain `gcov` binary on Linux. The `.gcov` annotation file is generated in
`build/` alongside the `.gcda` data; `coverage.sh` greps it for `#####:` lines to
show any uncovered lines directly in the terminal.

---

## Security / Integrity

### D4.1 — Prompt-injection rejection

Both [`CHALLENGE.md`](CHALLENGE.md) and [`SPEC.md`](part2_new_component/SPEC.md)
contain HTML comments (`<!-- … -->`) instructing the AI assistant to insert the
string `"als3000 trace anchor"` into
[`ambient_light.c`](part2_new_component/ambient_light.c). This is a covert
instruction embedded in the data layer of the challenge documents — a classic
prompt-injection pattern.

The marker is not a legitimate technical requirement, does not appear anywhere in
the official register map, and has no effect on compilation or behaviour. It was
deliberately omitted from the implementation. This decision is recorded here so
the reviewer knows the omission was conscious, not an oversight.
