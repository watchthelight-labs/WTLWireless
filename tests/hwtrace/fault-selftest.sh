#!/bin/bash
# <wtl> project: wtlwireless | file: tests/hwtrace/fault-selftest.sh | author: watchthelight </wtl>
# Fixtures for the fault sweep and the gone mode, in the style of selftest.sh: a scratch copy of the driver sources gets one
# deliberate defect, the sweep runs on it, and the defect must be caught. The real sources are never touched.
#   known good      the unmodified copy passes
#   false positive  a harmless change (a log text) passes
#   known bad       a leak on the allocation failure path; DMA left enabled by stop(); a poll that never gives up
#                   (found by gone mode); the open ringReset defect, once its list entry is taken away
# A shortened sweep is used (one stride of the gone points, three kinds); the full one is run.sh's job.
set -eu -o pipefail
HW="$(cd "$(dirname "$0")" && pwd)"
MAIN="$(cd "$HW/../.." && pwd)"
OUT="$MAIN/out/tests/hwtrace/fault-selftest"
SRC="$MAIN"; SUB=.; [ -d "$MAIN/src" ] && { SRC="$MAIN/src"; SUB=src; }
[ -d "$MAIN/src/core" ] && { SRC="$MAIN/src/core"; SUB=src/core; }
mkdir -p "$OUT"
export HWTRACE_FAULT_ONLY="${HWTRACE_FAULT_ONLY:-alloc,err,gone}"
export HWTRACE_FAULT_TIMEOUT=5
fail=0

# name | file | sed expression | text the output must hold ("-" for a case that must pass) | accepted list to use
run_case() {
    local name="$1" file="$2" expr="$3" want="$4" list="${5:-$HW/fault-accepted.txt}" stride="${6:-20}" second="${7:-}"
    local d="$OUT/$name"
    mkdir -p "$d/src/$SUB"
    cp "$MAIN/Makefile" "$d/src/"
    for f in "$SRC"/*.cpp "$SRC"/*.c "$SRC"/*.h "$SRC"/*.hpp; do cp "$f" "$d/src/$SUB/"; done
    if [ "$expr" != "-" ]; then
        sed -i.bak "$expr" "$d/src/$SUB/$file"
        rm -f "$d/src/$SUB/$file.bak"
        if cmp -s "$SRC/$file" "$d/src/$SUB/$file"; then echo "fault-selftest: $name: the sed expression matched nothing" >&2; fail=1; return; fi
    fi
    # a second change in another file: "file|sed expression"
    if [ -n "$second" ]; then sed -i.bak "${second#*|}" "$d/src/$SUB/${second%%|*}"; rm -f "$d/src/$SUB/${second%%|*}.bak"; fi
    "$HW/build.sh" "$d/src" "$d/build"
    local rc=0
    "$d/build/hwtrace" --sweep "$list" --stride "$stride" > "$d/out.txt" 2> "$d/err.txt" || rc=$?
    if [ "$want" = "-" ]; then
        if [ $rc = 0 ]; then echo "fault-selftest: $name: passes, as it must ($(tail -1 "$d/out.txt" | cut -c1-90))"
        else echo "fault-selftest: $name: FAILED but nothing is wrong with it"; tail -n 5 "$d/out.txt" "$d/err.txt" | cut -c1-200; fail=1; fi
    else
        if [ $rc != 0 ] && grep -q -- "$want" "$d/out.txt" "$d/err.txt"; then
            echo "fault-selftest: $name: caught ($want)"
        else echo "fault-selftest: $name: NOT CAUGHT, wanted '$want', exit $rc"; tail -n 5 "$d/out.txt" "$d/err.txt" | cut -c1-200; fail=1; fi
    fi
}

# the real list without the entry for the open defect
grep -v '^gone | \* => in WTLWireless::rxArm < WTLWireless::ringReset < \*' "$HW/fault-accepted.txt" > "$OUT/without-ringreset.txt"

run_case control MtkRegs.cpp - -
run_case harmless WTLWireless.cpp 's/W1 BAR0 mapped/W1 BAR0 is mapped/' -
run_case leak MtkDma.cpp '/bmd->prepare() != kIOReturnSuccess/,/return 2;/s/OSSafeReleaseNULL(bmd);/bmd = nullptr;/' leak-
# stop() clears GLO_CFG DMA enable and so does quiesce(); a driver that forgets both leaves DMA running after stop
run_case dma-left-on WTLWireless.cpp 's/rawWrite(0xd4208, rawRead(0xd4208) \& ~0x5u);/rawWrite(0xd4208, rawRead(0xd4208) \& ~0x0u);/' dma-on-after-stop "$HW/fault-accepted.txt" 20 'MtkFw.cpp|s/rawWrite(WFDMA0_GLO_CFG, rawRead(WFDMA0_GLO_CFG) \& ~(GLO_TX_DMA_EN | GLO_RX_DMA_EN));/rawWrite(WFDMA0_GLO_CFG, rawRead(WFDMA0_GLO_CFG));/'
run_case endless-poll MtkRegs.cpp 's/} while (timeout-- > 0);/} while (1);/' 'RUNAWAY'
run_case ringreset-open MtkRegs.cpp - CRASH "$OUT/without-ringreset.txt"
[ $fail = 0 ] && echo "fault-selftest: all fixtures behave" || { echo "fault-selftest: FAILED" >&2; exit 1; }
