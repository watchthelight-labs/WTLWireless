#!/bin/bash
# <wtl> project: wtlwireless | file: tests/hwtrace/chips-selftest.sh | author: watchthelight </wtl>
# Fixtures for chips_test: a scratch copy of the sources gets one deliberate defect in the chip table (or in a use of it)
# and the chip table checks must fail on it. The unmodified copy and a harmless change (a comment) must pass.
set -eu -o pipefail
HW="$(cd "$(dirname "$0")" && pwd)"
MAIN="$(cd "$HW/../.." && pwd)"
OUT="$MAIN/out/tests/hwtrace/chips-selftest"
SRC="$MAIN"; SUB=.; [ -d "$MAIN/src" ] && { SRC="$MAIN/src"; SUB=src; }
[ -d "$MAIN/src/core" ] && { SRC="$MAIN/src/core"; SUB=src/core; }
mkdir -p "$OUT"
fail=0

# name | file | sed expression | text the output must hold ("-" for a case that must pass)
run_case() {
    local name="$1" file="$2" expr="$3" want="$4"
    local d="$OUT/$name"
    mkdir -p "$d/src/$SUB"
    cp "$MAIN/Makefile" "$d/src/"
    for f in "$SRC"/*.cpp "$SRC"/*.c "$SRC"/*.h "$SRC"/*.hpp; do cp "$f" "$d/src/$SUB/"; done
    if [ "$expr" != "-" ]; then
        sed -i.bak "$expr" "$d/src/$SUB/$file"
        rm -f "$d/src/$SUB/$file.bak"
        if cmp -s "$SRC/$file" "$d/src/$SUB/$file"; then echo "chips-selftest: $name: the sed expression matched nothing" >&2; fail=1; return; fi
    fi
    local rc=0
    "$HW/chips.sh" "$d/src" > "$d/out.txt" 2> "$d/err.txt" || rc=$?
    if [ "$want" = "-" ]; then
        if [ $rc = 0 ]; then echo "chips-selftest: $name: passes, as it must"
        else echo "chips-selftest: $name: FAILED but nothing is wrong with it"; tail -5 "$d/out.txt" "$d/err.txt" | cut -c1-200; fail=1; fi
    else
        if [ $rc != 0 ] && grep -q -- "$want" "$d/out.txt" "$d/err.txt"; then echo "chips-selftest: $name: caught ($want)"
        else echo "chips-selftest: $name: NOT CAUGHT, wanted '$want', exit $rc"; tail -5 "$d/out.txt" "$d/err.txt" | cut -c1-200; fail=1; fi
    fi
}

run_case control MtkChip.cpp - -
run_case harmless MtkChip.cpp 's|// WF_MCU_BUS_CR_REMAP|// the first window|' -
run_case rx-ring MtkChip.cpp 's/^        0, 2,$/        2, 2,/' 'share ring'
run_case pci-id MtkChip.cpp 's/{ 0x7927, 0x6639, 0x0738, 0 }/{ 0x7927, 0x0717, 0x0738, 0 }/' 'is in both'
run_case window-overlap MtkChip.cpp 's/{ 0x820e4000, 0x021000, 0x0000400 }/{ 0x820e4000, 0x021000, 0x0000800 }/' 'overlaps'
run_case prefetch-gap MtkChip.cpp 's/{ 0x684, pf(0x0040, 0x4) }/{ 0x684, pf(0x0050, 0x4) }/' 'prefetch offset'
run_case reset-path MtkChip.cpp 's/^        0,                                          \/\/ no WFSYS_SW_RST_B/        0x7c000140,                                 \/\/ no WFSYS_SW_RST_B/' 'cbtop and wfsysRst'
run_case irq-bit MtkChip.cpp 's/^        1u << 14, 1u << 12,  /        1u << 14, 1u << 14,  /' 'share the interrupt mask'
run_case edge-used MtkScan.cpp 's/MDP_DCR0 = 0x820cc800/MDP_DCR0 = 0x820ce000/' 'the driver uses this address'
[ $fail = 0 ] && echo "chips-selftest: all fixtures behave" || { echo "chips-selftest: FAILED" >&2; exit 1; }
