#!/bin/bash
# <wtl> project: wtlwireless | file: tests/bt/run.sh | author: watchthelight </wtl>
# Host tests for the Bluetooth part: the USB ids in its Info.plist, and the loader itself (src/bt/WTLWirelessBt.cpp compiled
# against small IOKit stubs, with the real firmware blob, talking to a scripted chip). Host clang with UBSan, not the kext
# flags (array bounds checks off, so that an overflow of the log is a failed check and not a trap). Writes only to the out/tests/ folder of the build.
set -euo pipefail
cd "$(dirname "$0")"
python3 -I plist_ids_test.py
OUT=../../out/tests/bt
mkdir -p "$OUT"
python3 -I ../../tools/gen_bt_firmware.py "$OUT/MtkBtFirmware.c" >/dev/null
THREADS=""; [ "$(uname -s)" = Linux ] && THREADS="-pthread"
clang -std=gnu11 -O0 -w -c "$OUT/MtkBtFirmware.c" -o "$OUT/MtkBtFirmware.o"
clang++ -std=gnu++17 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-invalid-offsetof -Wno-unused-function -Wno-format -Werror $THREADS \
  -fsanitize=undefined -fno-sanitize=array-bounds -fno-sanitize-recover=undefined -Istub bt_host_test.cpp "$OUT/MtkBtFirmware.o" -o "$OUT/bt_host_test"
"$OUT/bt_host_test"
