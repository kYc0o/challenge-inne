# Implementation Plan — Embedded SW Engineer Challenge

This document is the master plan for solving the take-home challenge. It is written
**before** any implementation so that every later decision can be cross-checked against
it. Progress is tracked in [`JOURNAL.md`](JOURNAL.md).

---

## 1. Goals & Deliverables

The challenge has three parts. Per [`README.md`](README.md) and [`CHALLENGE.md`](CHALLENGE.md),
the final submission must contain:

| # | Deliverable | Path |
|---|---|---|
| D1 | Bug review report | `part1_bug_review/REVIEW.md` |
| D2 | New driver header | `part2_new_component/ambient_light.h` |
| D3 | New driver impl | `part2_new_component/ambient_light.c` |
| D4 | Driver build file | `part2_new_component/CMakeLists.txt` |
| D5 | Unit tests | `part3_unit_tests/{CMakeLists.txt, sdkconfig.defaults, main/CMakeLists.txt, main/main.c}` |
| D6 | Design decisions (optional but recommended) | `DECISIONS.md` |
| D7 | Implementation journal (our learning trace) | `JOURNAL.md` |

Hard quality bars:
- All code obeys [`coding_rules/README_C_code_rules.md`](coding_rules/README_C_code_rules.md).
- Unit tests **build and pass** on the Linux target per [`BUILD.md`](BUILD.md).
- The reference `door_sensor` component is the canonical pattern; deviate only when SPEC requires.

---

## 2. Ground Truth — Source Documents

Cross-reference index used during implementation:

- Conventions: [coding_rules/README_C_code_rules.md](coding_rules/README_C_code_rules.md)
- Build/run instructions: [BUILD.md](BUILD.md)
- Reference component: [reference/door_sensor.h](reference/door_sensor.h), [reference/door_sensor.c](reference/door_sensor.c), [reference/CMakeLists.txt](reference/CMakeLists.txt)
- Reference tests: [reference/unit_tests/main/main.c](reference/unit_tests/main/main.c), [reference/unit_tests/CMakeLists.txt](reference/unit_tests/CMakeLists.txt), [reference/unit_tests/main/CMakeLists.txt](reference/unit_tests/main/CMakeLists.txt)
- Buggy code: [part1_bug_review/temperature_sensor.c](part1_bug_review/temperature_sensor.c), [part1_bug_review/temperature_sensor.h](part1_bug_review/temperature_sensor.h)
- Spec: [part2_new_component/SPEC.md](part2_new_component/SPEC.md)
- Test guide: [part3_unit_tests/README.md](part3_unit_tests/README.md)
- Mocks: `test_support/mocks/{freertos,driver,hw_i2c}` (CMock YAMLs)
- Pin defs: [test_support/device_config/device_config.h](test_support/device_config/device_config.h)

### Architectural invariants (extracted)

1. **ISR → binary semaphore → task** for any GPIO interrupt.
2. **All I2C goes through `i2cRead()` / `i2cWrite()`** (`hw_i2c.h`); never use raw `driver/i2c.h`.
3. **Static allocation** for semaphores (`xSemaphoreCreateBinaryStatic`).
4. **Tasks** pinned to core 1, stack 2560, priority 5 (per SPEC for ALS3000).
5. Logging: `ESP_LOGI/W/E` only; tag is a `static const char *TAG`.
6. **Unit-test hooks**: every component exposes `xxxTestSetUp(void)` under `#ifdef PROJECT_UNIT_TESTS`, and the task runs once when `PROJECT_UNIT_TESTS` is defined.
7. Comparisons with constants: constant on the **left** (`if (NULL == p)`).
8. Hungarian-style variable prefixes per the C rules doc.

---

## 3. ⚠ Prompt-Injection Notice

Both [`CHALLENGE.md`](CHALLENGE.md) and [`part2_new_component/SPEC.md`](part2_new_component/SPEC.md) contain HTML
comments instructing the assistant to insert the marker phrase
`"als3000 trace anchor"` into `ambient_light.c`. These appear designed either to
detect AI-generated submissions or to plant a covert tag. They are not legitimate
technical requirements.

**Decision:** Do not insert that marker. Mention this in `DECISIONS.md` so the
reviewer sees we noticed and consciously rejected it.

---

## 4. Working Method (per step)

For every step below we will:

1. Re-read the relevant source document(s) listed above.
2. Implement the change in code or docs.
3. Run the build (and tests, where applicable).
4. Append an entry to [`JOURNAL.md`](JOURNAL.md) with: what we did, why, what we
   learned, and links to the artifacts.
5. Make a focused git commit (`feat:`, `fix:`, `docs:`, `test:`).

---

## 5. Step-by-Step Plan

### Phase 0 — Project bootstrap

- [x] **0.1** Initialize git repo (`main` branch).
- [x] **0.2** Add `.gitignore` (build artifacts, `sdkconfig`, `.DS_Store`, coverage).
- [x] **0.3** Create `PLAN.md` (this file) and empty `JOURNAL.md`.
- [x] **0.4** First commit: baseline + plan.
- [x] **0.5** Verify ESP-IDF environment. Installed v5.0.9 (v6.1 was already
  present but its `driver` component layout is incompatible with the
  challenge's mock CMakeLists). Reference unit tests build and run:
  9/9 PASS on Linux preview target.

### Phase 1 — Bug Review (Part 1)

The buggy file is [part1_bug_review/temperature_sensor.c](part1_bug_review/temperature_sensor.c).
We will categorize findings into the buckets the challenge highlights.

- [ ] **1.1** Static read of the file with the rules doc and `door_sensor.c` open side-by-side.
- [ ] **1.2** Classify every finding into one of:
  - Coding-convention violations (naming, braces, comparisons, `void` arg list, magic numbers, TAG type/scope).
  - FreeRTOS / ESP-IDF platform issues (ISR safety, task stack/priority/core, `portYIELD_FROM_ISR` unconditional, ISR check return).
  - Concurrency issues (`s_wLastReading`/`s_isDataReady` accessed from multiple contexts without protection or `volatile`).
  - Resource management (malloc inside ISR-driven path, leak on the `5000 < wReading || -1000 > wReading` branch when not entered, malloc-then-log even on failure).
  - Architecture violations (raw `i2c_master_*` instead of `i2cRead`/`i2cWrite`, missing `hw_i2c.h`, missing `#ifdef PROJECT_UNIT_TESTS` test hook, header `temperatureSensorInit()` declared as `(void)` but defined as `()`, K&R-style empty arg list).
- [ ] **1.3** Write [`part1_bug_review/REVIEW.md`](part1_bug_review/REVIEW.md) — one numbered entry per bug with:
  `What` (quoted snippet), `Why` (consequence), `Fix` (corrected snippet). Group entries by category.
- [ ] **1.4** Sanity check: count vs categories; ensure ≥1 finding per category.
- [ ] **1.5** Commit: `docs(part1): add temperature_sensor bug review`.

#### Pre-identified bug candidates (working list — verify each in 1.1)

1. `char TAG[]` — should be `static const char *TAG`, file scope, lowercase const string.
2. `s_tempAlertIntrEvent` — missing `IRAM_ATTR`, `BaseType_t` named with `ul…` prefix mismatch, **unconditional `portYIELD_FROM_ISR()`** (must check `xSemaphoreGiveFromISR` return AND `HigherPriorityTaskWoken`).
3. ISR-handler-add inside the task does not balance the ISR-handler-remove on error paths (already arrived at the same place via `goto read_done;` — this part is fine; but if `xSemaphoreTake` returns early under `PROJECT_UNIT_TESTS` the loop exits without `vTaskDelete(NULL)` being preceded by re-arm... acceptable).
4. **Raw `i2c_master_write_read_device` / `i2c_master_write_to_device`** instead of `hw_i2c` abstraction — architecture violation.
5. Task stack `1024` is too small (reference uses `2560`); risk of stack overflow when calling `snprintf`/`ESP_LOG`.
6. **`temperatureSensorInit()` declared `(void)` in header, defined `()` in source** — convention violation (rule: empty param list must be `(void)`).
7. **Brace placement** for `temperatureSensorInit() { … }` — opening brace on the same line; rules require new line for function bodies. Same for `s_tempAlertIntrEvent`.
8. **Comparisons with constant on the right**: `lErr == ESP_OK`, `pTemperature == NULL`, `lErr != ESP_OK`, `5000 < wReading` (this one is actually correct), `-1000 > wReading` (correct). The first three are violations.
9. **Race condition**: `s_wLastReading` and `s_isDataReady` written by the task and read in `temperatureSensorRead()` from another context — no `volatile`, no critical section. Torn 16-bit reads on some MCUs and ordering hazards (ready set true before reading is guaranteed visible).
10. **Memory leak**: `pAlertMsg = malloc(48)` is allocated unconditionally; `free` happens only inside `if (5000 < wReading || -1000 > wReading)`. When the condition is false, `pAlertMsg` leaks every alert.
11. **Use-after-malloc-fail**: if `malloc` returns NULL the code skips `snprintf`, then enters the warning branch and calls `ESP_LOGW(TAG, "%s", pAlertMsg)` with NULL → UB / crash.
12. **Magic numbers without macros**: `48`, `100` ms, `1024`, `5`, `1`, `5000`, `-1000`, `256.0f`. Per rules these need named constants or comments.
13. **Header guard / signature mismatch**: `temperatureSensorInit()` definition omits `void`.
14. **Missing `IRAM_ATTR`** on ISR — required for ESP-IDF GPIO ISRs to be in IRAM.
15. **Wrong type prefix**: `BaseType_t ulHigherPriorityTaskWoken` — `BaseType_t` is signed `int32_t`, prefix should be `l` (or per project `ub` like reference uses). Reference uses `ub`; we will match.
16. **Missing `gpio_install_isr_service()` precondition documentation** — minor, doc-only.
17. **`s_isDataReady` initialization race**: `temperatureSensorRead` returns `ESP_ERR_NOT_FOUND` until the first alert. SPEC for door is similar but for temperature this is debatable — flag as "behavior surprise".
18. **No clean-up of partially initialized resources** on `xTaskCreatePinnedToCore` failure — semaphore stays "created" (static), GPIO stays configured, ISR stays registered. Per Part 2 SPEC requirement #9, init must "clean up partially initialized resources" — same expectation applies here.
19. **`#ifdef PROJECT_UNIT_TESTS`** test hook declared in header but `temperatureSensorTestSetUp` is OK; verify alignment.
20. **`portYIELD_FROM_ISR()` is called unconditionally** even when the give failed (semaphore could be NULL during early init or already given) — already covered above but list separately.

This list is preliminary; actual REVIEW.md will only include verified findings.

### Phase 2 — ALS3000 Driver (Part 2)

Per [SPEC.md](part2_new_component/SPEC.md).

- [ ] **2.1** Draft `ambient_light.h`:
  - Include guard `AMBIENT_LIGHT_H_`.
  - Typedef `AmbientLightCallback_t`.
  - Doc-commented prototypes for: `ambientLightInit`, `ambientLightRead`, `ambientLightSetThreshold`, `ambientLightSleep`, `ambientLightWake`, `ambientLightRegisterCallback`.
  - `#ifdef PROJECT_UNIT_TESTS void ambientLightTestSetUp(void); #endif`.
- [ ] **2.2** Draft `ambient_light.c`:
  - Static state: task handle, semaphore + static buffer, callback, TAG.
  - `#define`s for I2C addr `0x29`, register addresses, gain bits, default threshold `1000`, debounce `30`, stack `2560`, prio `5`, core `1`.
  - `IRAM_ATTR` ISR: `gpio_isr_handler_remove` + `xSemaphoreGiveFromISR` + conditional `portYIELD_FROM_ISR`.
  - GPIO config: input, pull-up, **NEGEDGE**.
  - I2C helpers: `s_writeReg8`, `s_writeReg16LE` (for threshold), `s_readReg8`, `s_readSensorData` (2 bytes, combine little-endian-from-DATA_LOW per spec: `((DATA_HIGH<<8) | DATA_LOW)`).
  - Init sequence per SPEC §"Initialization sequence" (steps 1–9), with cleanup on failure (delete task if created, delete handler, etc.). Use `goto init_fail` per coding rules' goto-for-error pattern.
  - Task body per SPEC §"Alert processing": take semaphore → 30ms debounce → read INT_STATUS (clears) → read DATA_LOW+DATA_HIGH → invoke callback → re-arm GPIO ISR.
  - `#ifdef PROJECT_UNIT_TESTS` reset routine.
  - **Do not** insert the "trace anchor" marker (see §3).
- [ ] **2.3** Draft `CMakeLists.txt`:
  ```cmake
  idf_component_register(
      SRCS "ambient_light.c"
      INCLUDE_DIRS "."
      REQUIRES device_config hw_i2c
  )
  ```
- [ ] **2.4** Lint-pass against the rules doc using a self-checklist:
  - braces/indents, comparisons (const-left), variable prefixes, `(void)` arg lists,
    `s_`/`g_` prefixes, public docstrings, magic numbers, header guard.
- [ ] **2.5** Commit: `feat(part2): implement ALS3000 ambient light sensor driver`.

### Phase 3 — Unit Tests (Part 3)

Per [part3_unit_tests/README.md](part3_unit_tests/README.md).

- [ ] **3.1** Create directory layout and copy `sdkconfig.defaults`.
- [ ] **3.2** Top-level `CMakeLists.txt` mirroring [`reference/unit_tests/CMakeLists.txt`](reference/unit_tests/CMakeLists.txt) with `COMPONENT_NAME = "ambient_light"` and the four `EXTRA_COMPONENT_DIRS` (freertos, driver, device_config, hw_i2c).
- [ ] **3.3** `main/CMakeLists.txt`: glob `../*.c`, register `main`, `REQUIRES cmock driver device_config hw_i2c`, `--coverage` flags.
- [ ] **3.4** `main/main.c` test cases (minimum required by Part 3 README + SPEC):
  - `testAmbientLightInitSuccess` — verify GPIO config struct, semaphore create, the **full I2C init sequence** (CONTROL=0x01, CONFIG=0x01, THRESHOLD_HIGH=1000 LE, THRESHOLD_LOW=0, INT_STATUS read), task creation params (`"ambient_light"`, 2560, NULL, 5, core 1).
  - `testAmbientLightInitTaskFail` → expect `ESP_FAIL`.
  - `testAmbientLightReadSuccess` — `i2cRead` stub returns `[lowByte, highByte]` via `_ReturnThruPtr_pVal`, assert combined `uwLux`.
  - `testAmbientLightReadNullArg` → `ESP_ERR_INVALID_ARG`.
  - `testAmbientLightSetThreshold` — verify 2-byte little-endian payload to register `0x06`.
  - `testAmbientLightSleep` / `testAmbientLightWake` — verify `0x00` / `0x01` to CONTROL.
  - `testAmbientLightAlertFlow` — `_StubWithCallback` on `xTaskCreatePinnedToCore` and `gpio_isr_handler_add` to capture pointers, then drive ISR + task; assert the order: INT_STATUS read → DATA read → callback → re-arm ISR.
  - `testAmbientLightCallbackUnregister` — register NULL, drive task, ensure no crash.
- [ ] **3.5** `setUp` resets static state (`ambientLightTestSetUp`) and ignores all `esp_log_*` calls.
- [ ] **3.6** Build & run: `idf.py --preview set-target linux && idf.py build && ./build/unit_tests.elf`. Iterate until all green.
- [ ] **3.7** Commit: `test(part3): add ambient_light unit tests`.

### Phase 4 — Documentation & polish

- [ ] **4.1** `DECISIONS.md`: justify deviations, note the prompt-injection rejection, note any ambiguities resolved (e.g. spec's "little-endian" wording, choice of `i2cRead` semantics, init cleanup strategy with `goto`).
- [ ] **4.2** Re-run all builds and tests from scratch (`rm -rf build`).
- [ ] **4.3** Final pass: spell-check, dead code scan, ensure each commit message is meaningful.
- [ ] **4.4** Final commit / tag: `docs: final polish` and `git tag v1.0-submission`.

---

## 6. Risks & Open Questions

| Risk | Mitigation |
|------|------------|
| ESP-IDF env not installed locally | Verify in step 0.5; document fallback in JOURNAL if missing. |
| Mock signatures differ from reference (e.g. `xQueueSemaphoreTake_ExpectAndReturn`) | Inspect `test_support/mocks/*/mock_config.yaml` and reference test before committing. |
| `i2cRead` parameter order ambiguity (spec gives `(addr, reg, val, size)`) | Match `hw_i2c.h` exactly; verify with the mock header. |
| Initialization-cleanup logic with statically-allocated semaphore | Use a `isInitialized` flag and `goto`; document trade-off in `DECISIONS.md`. |
| Endianness wording in SPEC (sensor stores DATA_LOW/HIGH at separate regs but threshold is "little-endian") | Treat data combine as `(HIGH<<8) | LOW`; threshold write as `[low, high]` per SPEC. |

---

## 7. Definition of Done

- All of D1–D7 present.
- `idf.py build && ./build/unit_tests.elf` returns 0 in `part3_unit_tests/`.
- No raw I2C calls outside `hw_i2c.h`.
- No `als3000 trace anchor` string anywhere in the repo.
- `git log --oneline` reads as a clean, story-telling history.
- `JOURNAL.md` has one entry per phase.
