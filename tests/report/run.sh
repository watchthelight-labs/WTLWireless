#!/bin/bash
# <wtl> project: wtlwireless | file: tests/report/run.sh | author: watchthelight </wtl>
# Host test for tools/mtk-report.sh and tools/mtk-redact.py: runs the report script against stand-in macOS commands that print
# made-up names, MAC addresses and serial numbers, then searches the finished archive for every one of them.
# Needs bash, python3 (3.9 or newer), tar, pkill. Writes only to ../../out/tests/report/.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p ../../out/tests/report
exec python3 -I test_report.py
