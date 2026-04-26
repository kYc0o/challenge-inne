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
