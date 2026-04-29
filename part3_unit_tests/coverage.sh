#!/usr/bin/env bash
#
# Build, run the test suite, and emit a coverage summary for ambient_light.c.
#
# Requirements:
#   - ESP-IDF v5.0.9 sourced (see BUILD.md / JOURNAL.md Phase 0).
#   - llvm-cov (ships with macOS Command Line Tools) OR gcov-NN (Linux).
#
# Usage:  ./coverage.sh
#
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="${HERE}/build"
SRC="$(cd "${HERE}/../part2_new_component" && pwd)/ambient_light.c"
GCDA="${BUILD}/esp-idf/main/CMakeFiles/__idf_main.dir${SRC%.c}.c.gcda"

cd "${HERE}"
idf.py --preview set-target linux >/dev/null
idf.py build >/dev/null

echo
echo "===== Test run ====="
"${BUILD}/unit_tests.elf"

echo
echo "===== Coverage (ambient_light.c) ====="
cd "${BUILD}"
if command -v xcrun >/dev/null 2>&1; then
    xcrun llvm-cov gcov -b -c "${GCDA}" 2>&1 | grep -E "^File|^Lines|^Branches|^Taken"
elif command -v gcov >/dev/null 2>&1; then
    gcov -b -c "${GCDA}" 2>&1 | grep -E "^File|^Lines|^Branches|^Taken"
else
    echo "no gcov / llvm-cov on PATH" >&2
    exit 1
fi

echo
echo "Uncovered lines (if any):"
grep -nE "^[ ]+#####:" "${BUILD}/ambient_light.c.gcov" | sed 's/^/  /' || echo "  (none)"
