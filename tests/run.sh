#!/bin/sh
# Builds and runs the test suite:
#  1. Klaus Dormann's 6502 functional test against the CPU core.
#  2. A scripted boot-and-play session compared against recorded LCD hashes.
# The Klaus test (GPLv3) is downloaded on first use rather than vendored.
set -eu

KLAUS_DIR=tests/klaus
KLAUS_BIN=$KLAUS_DIR/6502_functional_test.bin
KLAUS_URL=https://raw.githubusercontent.com/Klaus2m5/6502_65C02_functional_tests/master/bin_files/6502_functional_test.bin
KLAUS_SHA256=fa12bfc761e6f9057e4cc01a665a7b800ff01ae91f598af1e39a1201d01953fd

if [ ! -f "$KLAUS_BIN" ]; then
  mkdir -p "$KLAUS_DIR"
  curl -fsSL -o "$KLAUS_BIN" "$KLAUS_URL"
fi
echo "$KLAUS_SHA256  $KLAUS_BIN" | shasum -a 256 -c - >/dev/null

make -s build/cpu_test build/headless

build/cpu_test "$KLAUS_BIN" 0 400 3469

build/headless obj_lu.bin nc1020.fls - tests/regress.txt > build/regress.out
if cmp -s build/regress.out tests/regress.expected; then
  echo "PASS: game regression ($(wc -l < tests/regress.expected | tr -d ' ') LCD hashes match)"
else
  echo "FAIL: game regression differs from tests/regress.expected"
  diff tests/regress.expected build/regress.out | head -20
  exit 1
fi
