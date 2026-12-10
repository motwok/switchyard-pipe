#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds a coverage preset, runs all tests and writes a Cobertura report.
# Usage: coverage-posix.sh [preset] [report]; GCOV names the gcov tool (macOS: "xcrun llvm-cov gcov").
set -eu
cd "$(dirname "$0")/.."
preset=${1:-linux-x64-coverage}
report=${2:-build/coverage-linux.xml}
cmake --preset "$preset" >/dev/null
cmake --build --preset "$preset" -- -k 0
find "build/$preset" -name '*.gcda' -delete
ctest --test-dir "build/$preset" --output-on-failure --timeout 900
gcovr --root . --filter 'src/' --exclude-lines-by-pattern '.*// coverage: excluded - .*' \
  --gcov-executable "${GCOV:-gcov}" --cobertura "$report" --print-summary "build/$preset" >/dev/null
echo "wrote $report"
