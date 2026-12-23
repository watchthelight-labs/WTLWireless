#!/bin/bash
# <wtl> project: wtlwireless | file: tests/native/run.sh | author: watchthelight </wtl>
# Host tests for the native front end: the channel encoding (host clang with UBSan, not the kext flags) and static checks of the sources.
# Writes only to the out/tests/ folder of the build.
set -euo pipefail
cd "$(dirname "$0")"
OUT=../out/tests; [ -d ../../src/native ] && OUT=../../out/tests   # beside the sources, or in tests/native/ of the bundle repo
mkdir -p "$OUT"
clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=undefined chanspec_test.c -o "$OUT/chanspec_test"
"$OUT/chanspec_test"
python3 -I native_static_test.py
python3 -I native_refused_test.py
