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
