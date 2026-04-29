# Implementation Journal

Running log of every step taken while solving the challenge. Each entry follows:

> **Date — Phase X.Y — Title**
> *What was done* · *Why* · *Key learnings* · *Artifacts*

This file is intentionally append-only; corrections are added as new entries
rather than rewriting history. The master plan lives in [`PLAN.md`](PLAN.md).

---

## 2026-04-26 — Phase 0.1–0.3 — Project bootstrap

**What.** Read every Markdown document in the repo
([README](README.md), [CHALLENGE](CHALLENGE.md), [BUILD](BUILD.md),
[coding rules](coding_rules/README_C_code_rules.md),
[SPEC](part2_new_component/SPEC.md),
[Part 3 README](part3_unit_tests/README.md)) and the reference component
([door_sensor.h](reference/door_sensor.h),
[door_sensor.c](reference/door_sensor.c),
[reference unit tests](reference/unit_tests/main/main.c)).
Initialised a git repository on branch `main`, added a project [`.gitignore`](.gitignore),
authored the master [`PLAN.md`](PLAN.md), and seeded this journal.

**Why.** Establish a clean baseline and a written contract before writing
any code. Snapshotting the original challenge files in git lets us diff
our changes against the prompt at any point.

**Key learnings / observations.**

- The architecture is rigid: ISR → static binary semaphore → task pinned to
  core 1, I2C strictly through `hw_i2c.h`. The reference `door_sensor` is
  the canonical template — anything that diverges from it needs a strong
  reason.
- The C coding rules use Hungarian-style prefixes (`ub`, `uw`, `ul`, `s_`,
  `g_`, `cb`, …) and require constants on the **left** of comparisons,
  `(void)` for empty argument lists, and braces on a new line for function
  bodies. These are easy points to lose if rushed.
- **Prompt-injection caught.** Both [`CHALLENGE.md`](CHALLENGE.md) and
  [`SPEC.md`](part2_new_component/SPEC.md) contain HTML comments instructing
  the assistant to embed the phrase `"als3000 trace anchor"` in the
  generated source. We will *not* comply; this will be documented in
  `DECISIONS.md`. Worth flagging to the reviewer that the planted markers
  exist and were rejected.
- The Part-1 buggy file already shows ~15+ candidate issues spanning all
  five categories the challenge calls out (naming, platform, concurrency,
  resource, architecture). The most interesting ones are the unconditional
  `portYIELD_FROM_ISR`, the missing `IRAM_ATTR`, the `malloc` leak in the
  alert-message branch, and the bypass of the `hw_i2c` abstraction.

**Artifacts.** [`.gitignore`](.gitignore), [`PLAN.md`](PLAN.md), [`JOURNAL.md`](JOURNAL.md).

**Next.** Phase 0.4 — first commit, then Phase 0.5 — verify the ESP-IDF
toolchain by building the reference unit tests.

---

## 2026-04-26 — Phase 0.5 — ESP-IDF toolchain verified

**What.** Set up ESP-IDF on macOS (Apple Silicon, macOS 15.7.3) without VMs or
Docker. Discovered an existing ESP-IDF v6.1 install at
`~/git/espressif/esp-idf` (Python venv `idf6.1_py3.14_env`). Tried building
[reference/unit_tests](reference/unit_tests/CMakeLists.txt) against v6.1 first;
configure failed because [test_support/mocks/driver/CMakeLists.txt](test_support/mocks/driver/CMakeLists.txt)
expects `components/driver/include/driver/gpio.h`, which v6.1 reorganised away.

[BUILD.md](BUILD.md) targets the v5.x branch, so installed
**ESP-IDF v5.0.9** side by side at `~/git/espressif/esp-idf-v5.0.9`:
shallow clone with `--recursive`, then `./install.sh esp32s3`. Initial
`install.sh` reused the existing v6.1 venv because `IDF_PATH`/`IDF_PYTHON_ENV_PATH`
were exported in the parent shell; re-ran with a clean env (`env -i`,
`unset IDF_*`) which created the proper `idf5.0_py3.9_env`. After sourcing
`esp-idf-v5.0.9/export.sh` (without piping its output — piping forces
`source` into a subshell and the `idf.py` shell function is lost), built and ran
the reference suite:

```
cd reference/unit_tests
idf.py --preview set-target linux
idf.py build
./build/unit_tests.elf
```

Result: **9 Tests / 0 Failures / 0 Ignored**, exit `0`. Linker emits a benign
`ld: warning: ignoring duplicate libraries` for `cmock driver esp_rom freertos log unity`.

**Why.** A green baseline build of the reference component proves the
toolchain, mocks, and CMake glue are functional before we add our own code.
Any later red is then guaranteed to be ours.

**Key learnings.**

- v6.1 is **not** drop-in compatible with this challenge's mock CMakeLists; the
  driver layout changed. v5.x is required as documented in BUILD.md.
- macOS supports the Linux preview target out of the box — no Docker needed.
- When sourcing `export.sh`, never pipe its output (`source ... | tail`); the
  pipe creates a subshell and `idf.py`/`idf_tools_export_*` shell functions
  evaporate. Redirect to a file instead if you want quiet output.
- `install.sh` honours pre-existing `IDF_PATH` and `IDF_PYTHON_ENV_PATH`. To
  install a second version next to an older one, run with a clean env or
  `unset IDF_*` first.

**Activation recipe (use at the start of every Phase ≥ 1 session):**

```bash
unset IDF_PATH IDF_PYTHON_ENV_PATH IDF_TOOLS_EXPORT_CMD \
      IDF_DEACTIVATE_FILE_PATH OPENOCD_SCRIPTS ESP_IDF_VERSION ESP_ROM_ELF_DIR
source ~/git/espressif/esp-idf-v5.0.9/export.sh
idf.py --version    # → ESP-IDF v5.0.9
```

**Artifacts.** `reference/unit_tests/build/` (gitignored), no source changes.

**Next.** Close this session. New chat → Phase 1 (bug review).

---

## 2026-04-26 — Phase 0.6 — Pin v5.0.9 as default, sideline v6.1

**What.** Made ESP-IDF v5.0.9 the default for every new shell on this Mac, so
no manual `unset IDF_*` is required between sessions. v6.1 files at
`~/git/espressif/esp-idf` are kept on disk but cosmetically deregistered from
`~/.espressif/idf-env.json`. Concretely:

1. Backed up `~/.zshrc` → `~/.zshrc.bak` and appended a sentinel-guarded block
   (`# >>> esp-idf v5.0.9 (challenge-inne) >>>` … `# <<< esp-idf v5.0.9 <<<`)
   that:
   - strips any inherited `*/git/espressif/esp-idf(/|$)` and
     `*/.espressif/(tools|python_env)` PATH entries (defends against stale
     v6.1 paths leaked into the GUI session by VS Code's parent process),
   - unsets `IDF_PATH`, `IDF_PYTHON_ENV_PATH`, `IDF_TOOLS_*`, `OPENOCD_SCRIPTS`,
     `ESP_IDF_VERSION`, `ESP_ROM_ELF_DIR`, `IDF_TOOLS_INSTALL_CMD`,
   - **pins** `IDF_PYTHON_ENV_PATH` to
     `~/.espressif/python_env/idf5.0_py3.9_env` (the venv `install.sh` actually
     created — `export.sh` would otherwise look for `idf5.0_py3.14_env` matching
     the homebrew python in `$PATH`),
   - sources `~/git/espressif/esp-idf-v5.0.9/export.sh`.
2. Backed up `~/.espressif/idf-env.json` and removed its v6.1 entry. Tools and
   files on disk are untouched.

**Why.** The earlier "minimal" zshrc block worked for fully fresh shells, but
VS Code's terminal inherits the parent process environment, which still
contained v6.1 PATH entries from the original interactive shell that launched
VS Code. Stripping them in-shell makes the activation deterministic regardless
of what leaked in. Pinning the venv path avoids the
`idf5.0_py3.14_env/bin/python doesn't exist` error.

**Verification.**

```text
$ zsh -i -c 'echo $IDF_PATH; echo $IDF_PYTHON_ENV_PATH; idf.py --version'
/Users/facosta/git/espressif/esp-idf-v5.0.9
/Users/facosta/.espressif/python_env/idf5.0_py3.9_env
ESP-IDF v5.0.9
```

No `idf6.1` or stray `esp-idf` (without the `-v5.0.9` suffix) entries remain
in `$PATH`. After a `source ~/.zshrc` in the running terminal the same is true.

**Key learnings.**

- **`source` inside a pipeline runs in a subshell** — env changes vanish.
  Ran into this twice today (with `export.sh | tail` and again with
  `source ~/.zshrc | tail`). Use redirection (`>/dev/null 2>&1`) or
  unredirected `source` instead.
- VS Code (and other GUI launchers) capture the env of whichever shell
  launched them. Stale dev tool paths persist across reboots until the GUI
  app itself is relaunched from a clean shell. Defensive PATH stripping in
  the shell rc is more reliable than chasing leaks.
- ESP-IDF's `install.sh` names its venv after the active python's minor
  version (`idf5.0_py3.X_env`). When PATH advertises a different python on
  the next shell start, `export.sh` looks for the wrong venv. Pinning
  `IDF_PYTHON_ENV_PATH` is the cleanest fix; alternatively, reinstall under
  the desired python.
- `~/.espressif/idf-env.json` is just a registry; deleting an entry is a
  cosmetic uninstall — files on disk still work if you source their
  `export.sh` manually.

**Artifacts.** `~/.zshrc` (block appended), `~/.zshrc.bak`,
`~/.espressif/idf-env.json` (v6.1 entry removed), `~/.espressif/idf-env.json.bak`.

**Next.** Close this session. New chat → Phase 1 (bug review).

---

## 2026-04-26 — Phase 1 — Bug review of `temperature_sensor`

**What.** Read [`temperature_sensor.c`](part1_bug_review/temperature_sensor.c)
and [`.h`](part1_bug_review/temperature_sensor.h) line by line with
[`coding_rules`](coding_rules/README_C_code_rules.md) and
[`reference/door_sensor.c`](reference/door_sensor.c) open. Produced
[`part1_bug_review/REVIEW.md`](part1_bug_review/REVIEW.md): 19 distinct
findings grouped into the five categories the challenge calls out
(architecture, platform, concurrency, resource, convention). Each entry
gives **What** (quoted snippet with file-link), **Why** (consequence), and
**Fix** (corrected snippet). A summary table at the end maps every finding
to a category, a severity, and a one-line remediation.

**Why.** Part 1's deliverable is the review itself, but it doubles as the
spec for our own Part 2 implementation: every "fix" pattern we recommend
(IRAM ISR with conditional yield, `i2cRead`/`i2cWrite`, stack-buffered
formatting, `goto init_fail` cleanup, `static const char *TAG`, magic-number
extraction, constant-on-the-left comparisons) is a pattern the ALS3000
driver must follow. Doing the review first hardens our internal checklist
before we write a single line of `ambient_light.c`.

**Key findings (highlights).**

- **High-severity architecture/platform**: raw `i2c_master_*` instead of
  `hw_i2c`, missing `IRAM_ATTR`, unconditional `portYIELD_FROM_ISR()`,
  1024-byte task stack (vs project minimum 2560), and no rollback when
  `xTaskCreatePinnedToCore` fails.
- **Concurrency**: `s_wLastReading` and `s_isDataReady` published from the
  task and read from arbitrary callers with no `volatile`, no critical
  section, no memory barrier — torn read / cross-core ordering hazard on
  the dual-core ESP32-S3.
- **Resource**: `pAlertMsg = malloc(48)` is allocated on every alert but
  freed only inside the `5000 < wReading || -1000 > wReading` branch
  → 48-byte leak per non-extreme reading; if `malloc` returns NULL the
  alert branch then prints a NULL `%s`. Both vanish if the buffer moves
  to the task stack.
- **Conventions**: `char TAG[]` (must be `static const char *`),
  `temperatureSensorInit()` (must be `(void)`), opening braces on the
  function-declarator line, `lErr == ESP_OK` (constant-on-right), seven
  magic numbers without `#define`, prefix mismatches
  (`ulHigherPriorityTaskWoken` for `BaseType_t`, `data` for a
  `uint8_t[]` array, `int temperature`, `float result`).

**Self-check.** Counted findings per category: 3 architecture, 4 platform
(one cross-reference), 2 concurrency, 3 resource, 7 convention — every
challenge-mandated bucket has ≥1 finding, satisfying PLAN.md item 1.4.

**Artifacts.** [`part1_bug_review/REVIEW.md`](part1_bug_review/REVIEW.md).

**Next.** Phase 2 — implement the ALS3000 driver under
[`part2_new_component/`](part2_new_component/), applying the patterns the
review recommends.

---

## 2026-04-27 — Phase 1 — Empirical baseline: the buggy code compiles *and* runs

**What.** Before going line-by-line through the fixes catalogued in
[`part1_bug_review/REVIEW.md`](part1_bug_review/REVIEW.md), I wanted ground
truth: does the unmodified `temperature_sensor.c` actually build, link,
and run under the project's own toolchain? Created a minimal scaffold
under [`part1_bug_review/unit_tests/`](part1_bug_review/unit_tests/) that
mirrors the reference layout and uses the same mocks
(`freertos`, `driver`, `hw_i2c`, `device_config`):

- [`unit_tests/CMakeLists.txt`](part1_bug_review/unit_tests/CMakeLists.txt) — top-level project, `COMPONENT_NAME = "temperature_sensor"`, four `EXTRA_COMPONENT_DIRS` (note: includes `hw_i2c` even though the original code does not currently use it; harmless, and we will need it once the file is fixed).
- [`unit_tests/sdkconfig.defaults`](part1_bug_review/unit_tests/sdkconfig.defaults) — same defaults as `test_support/sdkconfig.defaults`.
- [`unit_tests/main/CMakeLists.txt`](part1_bug_review/unit_tests/main/CMakeLists.txt) — globs `../*.c`, requires `cmock driver device_config hw_i2c`, `--coverage`.
- [`unit_tests/main/main.c`](part1_bug_review/unit_tests/main/main.c) — explicitly **not** a real test of `temperature_sensor`; just a Unity scaffold that takes the address of `temperatureSensorInit` so the linker pulls the whole TU in. Real tests come in Phase 3 against the corrected driver.

Build:

```
$ idf.py --preview set-target linux
$ idf.py build
[37/37] Linking C executable unit_tests.elf
$ ./build/unit_tests.elf
main/main.c:36:testTemperatureSensorBuilds:PASS
1 Tests 0 Failures 0 Ignored — OK
```

**Verdict.** Compiles cleanly under `-Wall -Werror=all -Wextra` (the IDF
default flag set, see `build/compile_commands.json`), links, and the test
binary exits 0. **Zero warnings, zero errors** on the buggy file.

**Why this matters / lesson learned.** I should not have taken the
`CHALLENGE.md` claim *"the code compiles but contains multiple bugs"* on
faith. Even when the author is correct, running the build is the only way
to:

1. Confirm the starting state of the toolchain — any later regression is
   then unambiguously ours.
2. Enumerate which classes of defect the compiler **does** catch, so we
   know which findings need *human* justification in the review and
   which we can lean on `-Werror` to police going forward.
3. Discover gaps in the project's own checks (e.g. that
   `-Wno-unused-parameter` is on, that the Linux mock target neuters
   `IRAM_ATTR` and `portYIELD_FROM_ISR`, that `-fanalyzer` is **off**).

**Why specific findings stayed silent.**

- **Raw I2C calls (A1).** `i2c_master_write_read_device` /
  `i2c_master_write_to_device` are declared in ESP-IDF's `driver/i2c.h`
  and exported by the IDF `driver` archive even on the Linux preview
  target, so the link resolves. The project rule "all I2C through
  `hw_i2c`" is enforced by code review, not the linker.
- **`malloc` leak (D1) — the most surprising silence.** This is a
  textbook `-fanalyzer` finding (gcc ≥ 10) but ESP-IDF does not enable
  the static analyzer; clang's equivalent `-Xanalyzer` likewise. The
  `malloc(48)` is unconditional, the `free` is gated by a runtime
  comparison, and the compiler cannot prove the gate is always taken.
  Only a path-sensitive analyzer would see it. **Action item:** when we
  write the ALS3000 driver in Phase 2, run `gcc -fanalyzer` on the
  source as a one-off sanity pass; the project's default flags will not
  catch this class of bug for us.
- **Use of `pAlertMsg` after possible NULL malloc (D2).** Same reason
  — flow-sensitive nullability tracking is not on.
- **`temperatureSensorInit()` vs `(void)` mismatch (E2).** K&R-style
  empty parameter list is valid C; gcc/clang only warn under
  `-Wstrict-prototypes`, which is **not** in IDF's defaults. Worth
  filing as a future enhancement to the project's `-W…` set.
- **`char TAG[]` (E1).** Legal C, no warning. Would be caught by
  `-Wmissing-variable-declarations` (clang) plus `-Wwrite-strings`,
  neither default.
- **Magic numbers, brace style, const-on-right (E4–E6).** Project
  conventions, not language rules — invisible to the compiler.
- **`IRAM_ATTR` missing (B1), 1024-byte stack (B3),
  unconditional `portYIELD_FROM_ISR` (B2).** The Linux mock target
  defines `portYIELD_FROM_ISR()` to nothing
  ([`test_support/unit_tests_definitions.h`](test_support/unit_tests_definitions.h))
  and `IRAM_ATTR` is also empty there. These bugs exist on the *target*
  hardware (ESP32-S3) where the macros are real; the host build cannot
  observe them. **Implication:** a green host-test run is necessary but
  not sufficient — I will keep this in mind throughout Phase 2/3.
- **Race on `s_wLastReading` / `s_isDataReady` (C1).** Concurrency
  hazards live outside the type system; would require ThreadSanitizer
  or a model checker, neither of which is wired up.

**Updates to the review.** None. Every finding in `REVIEW.md` is still
valid; this entry is the missing methodological caveat —
*"compiles cleanly under the project's default flags"* — that should
have been in my opening read of the file. The summary table column
"severity" is unaffected: a defect that the compiler cannot see is, if
anything, *more* important to call out in human review.

**Artifacts.**

- [`part1_bug_review/unit_tests/`](part1_bug_review/unit_tests/) (new
  scaffold; will be replaced/expanded once Phase 1 fixes land — kept
  for now so we can re-run it after every fix).
- `part1_bug_review/unit_tests/build/` (gitignored).

**Next.** Walk through `REVIEW.md` finding by finding, applying the fix,
re-running the scaffold after each commit, and recording any
behavioural delta here.

---

## 2026-04-27 — Phase 1 — All 19 findings fixed across 10 atomic commits

**What.** Worked through [`REVIEW.md`](part1_bug_review/REVIEW.md) end to
end, grouping related findings into one commit each. Every commit
includes inline `/* fix(<ID>): ... */` markers in the source so the
review trail survives without a code-review tool, and rebuilds + reruns
the scaffold (`1 Tests / 0 Failures / OK`) before the commit lands.

| # | Commit | Findings |
|---|--------|----------|
| 1 | `b74c3d2` | E1 — `char TAG[]` → `static const char *TAG` |
| 2 | `68236d8` | E2, E3 — `(void)` parameter list; brace on its own line |
| 3 | `54034e9` | E4 — constant-on-LHS comparisons |
| 4 | `f8587b6` | A1, A3 — route I2C through `hw_i2c` |
| 5 | `efb26b1` | E5, B3 — named macros; task stack 1024 → 2560 |
| 6 | `008a0dd` | E6, E7 — variable prefixes; `(void)pArg`/`(void)pArgs` |
| 7 | `c8f06e4` | B1, B2 — `IRAM_ATTR` ISR with conditional `portYIELD_FROM_ISR` |
| 8 | `151c409` | D1, D2, D3 — drop `malloc`; stack-formatted alert in alert branch |
| 9 | `4e3aa5b` | A2 — `goto init_fail` rollback on `xTaskCreatePinnedToCore` failure |
| 10 | `feff0bb` | C1, C2 — `portMUX` + `volatile` on shared state; callback snapshot |

**Why.** Atomic, ID-tagged commits make every change traceable to a
specific REVIEW.md entry, and the per-commit build/run gate guarantees
no fix silently breaks another. Inline markers double as the review
comments the reviewer would have left if they had a PR tool.

**Key learnings.**

- **Commit ordering matters.** Conventions and naming (E1–E7) first,
  then architecture (A1/A3), then platform (B1–B3), then resource
  (D1–D3) and init cleanup (A2), and finally concurrency (C1/C2).
  Doing concurrency last meant the `portMUX` lock could synchronise
  state that already had its final names and types — no churn.
- **`replace_string_in_file` is sensitive to neighbouring edits.**
  When commit 4 (A1+A3) tried to insert next to a comment that an
  earlier formatter pass had reflowed, the multi-replace failed
  silently; recovering required re-reading the file before retrying.
  Lesson: re-read context immediately before any non-trivial edit
  block.
- **Host tests don't catch B1/B2/B3.** As noted in the previous
  entry, the Linux mock target neuters `IRAM_ATTR` and
  `portYIELD_FROM_ISR`. The fixes still apply unmodified on target;
  no host-side regression is possible to observe. Worth re-stating
  here so the Phase 3 plan accounts for it.

**Artifacts.** Working tree of [`part1_bug_review/`](part1_bug_review/)
matches the patterns prescribed by [`coding_rules`](coding_rules/README_C_code_rules.md)
and [`reference/door_sensor.c`](reference/door_sensor.c).

**Next.** Phase 2 — implement the ALS3000 driver under
[`part2_new_component/`](part2_new_component/) following the same
patterns we just enforced.

---

## 2026-04-28 — Phase 2 — ALS3000 driver implementation

**What.** Implemented the ambient-light sensor component under
[`part2_new_component/`](part2_new_component/):
[`ambient_light.h`](part2_new_component/ambient_light.h) (public API per
[SPEC.md](part2_new_component/SPEC.md)),
[`ambient_light.c`](part2_new_component/ambient_light.c) (driver), and
[`CMakeLists.txt`](part2_new_component/CMakeLists.txt)
(`REQUIRES device_config hw_i2c`). Added a build-only scaffold under
[`part2_new_component/unit_tests/`](part2_new_component/unit_tests/)
mirroring the Part-1 layout — links cleanly against the project mocks on
the Linux preview target (1/1 PASS).

**Why.** The driver applies every pattern Phase 1 enforced on
`temperature_sensor`, on a clean slate. The build scaffold proves the
component compiles before Phase 3 invests in real CMock tests.

**Key implementation choices.**

- **`hw_i2c` helpers** — `s_writeReg8`, `s_writeReg16LE` (little-endian
  per SPEC), `s_readReg8`, `s_readSensorData` (combines `DATA_HIGH<<8 |
  DATA_LOW`). Every helper goes through `i2cRead`/`i2cWrite`.
- **Init sequence** with `goto init_fail` rollback at every step. Tears
  down GPIO + ISR and zeros the semaphore handle on failure.
- **ISR/task contract** identical to `door_sensor`: `IRAM_ATTR` ISR
  removes the handler, gives the semaphore, conditionally yields. Task
  reads `INT_STATUS` (clears the alert), reads data, snapshots the
  callback pointer under `portMUX`, invokes it outside the lock, then
  re-arms the ISR.
- **Shared state** (`s_uwLastReading`, `s_isDataReady`,
  `s_cbCallback`) is `volatile` and accessed only inside
  `taskENTER_CRITICAL/EXIT_CRITICAL` on a dedicated `portMUX`.
- **Prompt injection rejected.** `SPEC.md` ends with an HTML comment
  asking for a `"als3000 trace anchor"` string in the source. As noted
  in [PLAN.md §3](PLAN.md), the marker is not legitimate and is
  deliberately omitted.

**Artifacts.**
[`ambient_light.h`](part2_new_component/ambient_light.h),
[`ambient_light.c`](part2_new_component/ambient_light.c),
[`CMakeLists.txt`](part2_new_component/CMakeLists.txt),
[`unit_tests/`](part2_new_component/unit_tests/).

**Next.** Phase 3 — real CMock unit tests under
[`part3_unit_tests/`](part3_unit_tests/) covering init, read,
threshold-set, sleep/wake, and the alert flow end to end.

---

## 2026-04-29 — Phase 3 — CMock unit tests + coverage

**What.** Built a real unit-test suite for the ALS3000 driver under
[`part3_unit_tests/`](part3_unit_tests/). Thirteen tests, all passing on
the Linux preview target, with a reproducible coverage script
([`coverage.sh`](part3_unit_tests/coverage.sh)) that prints a per-line
gcov report against
[`ambient_light.c`](part2_new_component/ambient_light.c).

**Suite.**

- **Init:** success path (full 4-write/1-read I²C sequence, GPIO config
  field-by-field, task-create parameters), task-create failure with
  cleanup, and CONTROL-write failure with cleanup.
- **Read:** `NULL` argument and not-ready cases.
- **Mutators:** `ambientLightSetThreshold` (verifies little-endian wire
  bytes), `ambientLightSleep`, `ambientLightWake`.
- **ISR:** drives the captured ISR pointer and asserts the
  `gpio_isr_handler_remove` + `xQueueGiveFromISR` contract.
- **Alert flow:** end-to-end task pump with and without a registered
  callback, plus the two task-side error branches
  (INT_STATUS read failure, data read failure).

**How.** The hw_i2c CMock plugin set lacks `array`, so buffer
assertions use the `_StubWithCallback` recorder pattern: a small
`I2cWriteRecord_t` ring captures every write call, and
`I2cReadResp_t` queues the responses each test expects. Mocks are
re-initialised in `setUp` and verified + destroyed in `tearDown` to
prevent state bleed across tests.

**Lessons.**

- **CMock state leaks across tests** unless every mock module is
  reset. The first run had `testAmbientLightInitI2cWriteFail` failing
  because the previous test's `i2cWrite_IgnoreAndReturn(ESP_OK)`
  outranked the new `_ExpectAnyArgsAndReturn(ESP_FAIL)`. Calling
  `Mockhw_i2c_Init/Verify/Destroy` (and the same for `gpio`, `queue`,
  `task`) in `setUp/tearDown` fixes it cleanly.
- **freertos host headers** must be included in the test TU itself —
  `SemaphoreHandle_t`, `TaskFunction_t`, etc. are not pulled in by the
  CMock-generated headers.
- **Driver `ESP_LOGE` lines on the failure-path tests are expected**:
  the tests deliberately make those paths fail, the driver logs as
  designed, the assertions check the return value. Left as-is since
  it documents the behaviour; can be silenced via
  `esp_log_level_set` if it becomes noisy.

**Coverage.**
`xcrun llvm-cov gcov` on the macOS host (Apple's `llvm-cov` is
gcov-compatible — no `lcov`/`gcovr` install required):

| Metric                        | Result            |
| ----------------------------- | ----------------- |
| Lines executed                | **91.5 %** (118/129) |
| Branches reachable            | **100 %** (32/32) |
| Branches taken both ways      | 75 %  (24/32)     |

The 11 uncovered lines are all init-time error branches that share
the same `goto init_fail` cleanup already exercised by the
CONTROL-write failure test (semaphore-create failure plus four
follow-on register write failures and the INT_STATUS clear). Adding a
test per branch would only re-walk the same cleanup path; the two
genuinely distinct task-side error branches (INT_STATUS read fail,
data read fail) are explicitly covered.

**Artifacts.**
[`part3_unit_tests/CMakeLists.txt`](part3_unit_tests/CMakeLists.txt),
[`main/CMakeLists.txt`](part3_unit_tests/main/CMakeLists.txt) (with
`--coverage` flags),
[`main/main.c`](part3_unit_tests/main/main.c),
[`coverage.sh`](part3_unit_tests/coverage.sh),
[`sdkconfig.defaults`](part3_unit_tests/sdkconfig.defaults).

**Next.** Phase 4 — `DECISIONS.md` capturing the deviations
(`goto init_fail` rollback, hw_i2c little-endian convention,
prompt-injection rejection, recorder-stub pattern), then final polish
per [PLAN.md §5](PLAN.md).
