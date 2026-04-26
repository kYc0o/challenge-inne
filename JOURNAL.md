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
