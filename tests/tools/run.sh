#!/bin/bash
# <wtl> project: wtlwireless | file: tests/tools/run.sh | author: watchthelight </wtl>
# Host tests for the helper files in tools/ and the Makefile rules that use them: firmware pins, symbol check pattern,
# UTF-8 text of mtkwifi. Needs python3 and clang. Writes only to ../../out/tests/tools/.
set -euo pipefail
cd "$(dirname "$0")"
OUT=../../out/tests/tools
mkdir -p "$OUT"
python3 -I test_tools.py "$OUT"
