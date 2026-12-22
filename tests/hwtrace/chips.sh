#!/bin/bash
# <wtl> project: wtlwireless | file: tests/hwtrace/chips.sh | author: watchthelight </wtl>
# chips.sh [<driver-dir> [<chip-table-dir>]]: build and run chips_test, the invariants over every row of the chip table.
# <driver-dir> (default: this repo) gives the sources that are scanned. <chip-table-dir> (default: the same src/core) is
# searched first for MtkChip.cpp, so a copy with a deliberate defect can be tested (see chips-selftest.sh).
set -eu -o pipefail
HW="$(cd "$(dirname "$0")" && pwd)"
MAIN="$(cd "$HW/../.." && pwd)"
DRV="$(cd "${1:-$MAIN}" && pwd)"
INC="$DRV"; [ -d "$DRV/src" ] && INC="$DRV/src"; [ -d "$DRV/src/core" ] && INC="$DRV/src/core"
FIRST="${2:-$INC}"
OUT="$MAIN/out/tests/hwtrace"
FWDIR="$OUT/fw"
mkdir -p "$FWDIR" "$OUT/chips"

FWC="$MAIN/out/gen/MtkFirmware.c"
if [ ! -f "$FWC" ]; then
    FWC="$FWDIR/MtkFirmware.c"
    GEN="$MAIN/gen_firmware.py"; [ -f "$GEN" ] || GEN="$MAIN/tools/gen_firmware.py"
    [ -f "$FWC" ] || (cd "$MAIN" && python3 "$GEN" "$FWC" >/dev/null)
fi
if [ ! -f "$FWDIR/MtkFirmware.o" ] || [ "$FWC" -nt "$FWDIR/MtkFirmware.o" ]; then
    clang -std=gnu11 -O0 -w -c "$FWC" -o "$FWDIR/MtkFirmware.o"
fi

EXE="$OUT/chips/chips_test.$$"
trap 'rm -f "$EXE"' EXIT
clang++ -std=gnu++17 -O0 -g -fsanitize=undefined -fno-sanitize-recover=undefined -w -I"$FIRST" -I"$INC" "$HW/chips_test.cpp" "$FWDIR/MtkFirmware.o" -o "$EXE"
SRCS=$(awk '/^SRCS *:=/ { f = 1; sub(/^SRCS *:= */, "") } f { c = sub(/\\$/, ""); printf "%s ", $0; if (!c) exit }' "$DRV/Makefile")
FILES=()
for s in $SRCS; do case "$(basename "$s")" in MtkChip.cpp|MtkFirmware.c) ;; *.cpp|*.c) FILES+=("$DRV/$s");; esac; done
"$EXE" "$INC/MtkRegs.cpp" "${FILES[@]}"
