#!/bin/bash
# <wtl> project: wtlwireless | file: tests/hwtrace/run.sh | author: watchthelight </wtl>
# Build the harness against the working-tree driver, run it twice, fail if the two traces differ.
# Writes out/tests/hwtrace/{trace.txt,functions-run.txt,functions-not-run.txt}.
set -eu -o pipefail
HW="$(cd "$(dirname "$0")" && pwd)"
MAIN="$(cd "$HW/../.." && pwd)"
OUT="$MAIN/out/tests/hwtrace"
B="$OUT/main"
mkdir -p "$OUT"

"$HW/build.sh" "$MAIN" "$B"

# A run that hangs counts as a failure: stop it after 120 s (timeout is GNU coreutils; macOS has gtimeout with coreutils from
# Homebrew, otherwise there is no limit).
if command -v timeout >/dev/null 2>&1; then TMO="timeout 120"; elif command -v gtimeout >/dev/null 2>&1; then TMO="gtimeout 120"; else TMO=""; fi
hw() {
    local rc=0
    $TMO "$B/hwtrace" "$@" || rc=$?
    if [ "$rc" = 124 ]; then echo "hwtrace: run stopped after 120 s (hung?): $*" >&2; fi
    return "$rc"
}
hw "$OUT/trace.txt" --cov "$OUT/functions-run.txt"
hw "$OUT/trace.2.txt"
if ! cmp -s "$OUT/trace.txt" "$OUT/trace.2.txt"; then
    echo "hwtrace: two runs differ" >&2
    diff -u "$OUT/trace.txt" "$OUT/trace.2.txt" | head -40 >&2 || true
    exit 1
fi
rm "$OUT/trace.2.txt"
LC_ALL=C sort -u -o "$OUT/functions-run.txt" "$OUT/functions-run.txt"

# every non-static driver function in the compiled objects, minus the ones that ran
nm -g --defined-only $(ls "$B"/obj/*.o | grep -v '/hw_') | awk 'NF==3 && $2=="T" {print $3}' | sed -e 's/^_\(_Z\)/\1/' -e 's/^_\([^Z]\)/\1/' | c++filt \
    | sed 's/(.*//' | grep -E '^(WTLWireless::|MtkWlan::|mtk_)' | LC_ALL=C sort -u > "$OUT/functions-all.txt"
LC_ALL=C comm -23 "$OUT/functions-all.txt" "$OUT/functions-run.txt" > "$OUT/functions-not-run.txt"
LC_ALL=C comm -12 "$OUT/functions-all.txt" "$OUT/functions-run.txt" > "$OUT/functions-run-public.txt"

w=$(grep -c '^W ' "$OUT/trace.txt" || true)
r=$(grep -c '^R ' "$OUT/trace.txt" || true)
m=$(grep -c '^MCU ' "$OUT/trace.txt" || true)
f=$(grep -c '^FWDL ' "$OUT/trace.txt" || true)
n=$(wc -l < "$OUT/trace.txt" | tr -d ' ')
u=$(grep -c '^UNEXPECTED\|^CRASH' "$OUT/trace.txt" || true)
echo "hwtrace: ok, two runs identical, UBSan clean"
echo "hwtrace: $n events: W $w, R $r, MCU $m, FWDL $f, unexpected $u"
echo "hwtrace: functions run $(wc -l < "$OUT/functions-run-public.txt" | tr -d ' ') of $(wc -l < "$OUT/functions-all.txt" | tr -d ' ') (lists in $OUT)"
[ "$u" = 0 ] || { echo "hwtrace: the trace holds UNEXPECTED or CRASH lines" >&2; exit 1; }

# ops v6 (chip facts, channels with a band) must agree with the older calls
hw "$OUT/trace.ops6.txt" --ops6
if grep -q '^UNEXPECTED' "$OUT/trace.ops6.txt" || [ "$(grep -c '^OPS6 ' "$OUT/trace.ops6.txt")" != 3 ]; then
  echo "hwtrace: ops v6 check failed" >&2; grep '^UNEXPECTED\|^OPS6' "$OUT/trace.ops6.txt" >&2; exit 1
fi
grep '^OPS6 ' "$OUT/trace.ops6.txt" | sed 's/^/hwtrace: /'

# unit checks on the live core: TX status parsing and the other defects fixed with a test (tests/hwtrace/checks.inc)
"$B/hwtrace" "$OUT/trace.checks.txt" --checks
if grep -q '^UNEXPECTED\|^CRASH\|^CHECK FAIL' "$OUT/trace.checks.txt" || ! grep -q '^CHECKS ok [1-9][0-9]* fail 0$' "$OUT/trace.checks.txt"; then
  echo "hwtrace: unit checks failed" >&2; grep '^UNEXPECTED\|^CRASH\|^CHECK FAIL\|^CHECKS' "$OUT/trace.checks.txt" >&2; exit 1
fi
echo "hwtrace: $(grep '^CHECKS' "$OUT/trace.checks.txt" | sed 's/^CHECKS //; s/ fail 0//; s/^ok /unit checks: /; s/$/ ok/')"

# stop() waits for the front end fallback thread call while it runs (feFallbackBusy). The shim never ends that call, so a stop
# with the flag set must use the whole wait (600 steps of 100 ms), and a stop without it not a single step more than the plain run.
"$B/hwtrace" "$OUT/trace.fenative.txt" --checks --bootarg mtkfe=native
"$B/hwtrace" "$OUT/trace.stopbusy.txt" --checks --bootarg mtkfe=native --stopbusy
sl() { grep -c '^SLEEP 100ms' "$1" || true; }
if grep -q '^UNEXPECTED\|^CRASH\|^CHECK FAIL' "$OUT/trace.fenative.txt" "$OUT/trace.stopbusy.txt" || [ "$(( $(sl "$OUT/trace.stopbusy.txt") - $(sl "$OUT/trace.fenative.txt") ))" != 600 ]; then
  echo "hwtrace: stop() does not wait for a running front end fallback (steps of 100 ms: $(sl "$OUT/trace.stopbusy.txt") with it, $(sl "$OUT/trace.fenative.txt") without)" >&2; exit 1
fi
echo "hwtrace: stop() waits for a running front end fallback: 600 steps of 100 ms at most, none when it is idle"

# The user client reads the core pointer once: stop() clears it while a call runs. In call() the word "core" may appear
# once (the copy); a second use is the old race. Source check, the user client is not part of the harness.
uc_reads() { awk '/^IOReturn WTLWirelessUserClient::call\(/ { on = 1 } on { sub(/\/\/.*/, ""); print } on && /^}/ { exit }' "$1" | grep -ow core | wc -l | tr -d ' '; }
UC="$MAIN/src/core/MtkUserClient.cpp"
[ -f "$UC" ] || { echo "hwtrace: MtkUserClient.cpp not found" >&2; exit 1; }
sed 's/wl->runAction(&WTLWireless::gatedUserCall, c,/wl->runAction(\&WTLWireless::gatedUserCall, core,/' "$UC" > "$OUT/MtkUserClient.second-read.cpp"
cmp -s "$UC" "$OUT/MtkUserClient.second-read.cpp" && { echo "hwtrace: the user client test case changed nothing" >&2; exit 1; }
[ "$(uc_reads "$UC")" = 1 ] || { echo "hwtrace: the user client call() reads the core pointer $(uc_reads "$UC") times, want 1" >&2; exit 1; }
[ "$(uc_reads "$OUT/MtkUserClient.second-read.cpp")" = 1 ] && { echo "hwtrace: the core pointer check did not see a second read" >&2; exit 1; }
echo "hwtrace: user client call() reads the core pointer once"

# a card without a chip table row (an ID no row lists) must not be touched at all.
# 0x7000 is in no MediaTek mt76 PCI ID table (checked against Linux v6.18 and master), so a future row for a real
# card (7961, 7922, 0608, 0616, 7920) cannot turn this check into a different one.
hw "$OUT/trace.unknown.txt" --pcidev 7000
t=$(grep -c -v '^PHASE \|^STEP \|^RESULT ' "$OUT/trace.unknown.txt" || true)
[ "$t" = 0 ] || { echo "hwtrace: unknown card: $t hardware events, want 0" >&2; grep -v '^PHASE \|^STEP \|^RESULT ' "$OUT/trace.unknown.txt" | head -5 >&2; exit 1; }
echo "hwtrace: unknown card (14c3:7000): no hardware access"

# the MT7927 row is matched but opt-in: without boot-arg mtk7927=1 it is report only, no register or config access
hw "$OUT/trace.7927off.txt" --pcidev 7927 --chip 7927 --lnkctl 43 --props
t=$(grep -c -v '^PHASE \|^STEP \|^RESULT \|^PROP ' "$OUT/trace.7927off.txt" || true)
if [ "$t" != 0 ] || ! grep -q '^PROP MtkChipMatched MT7927' "$OUT/trace.7927off.txt" || ! grep -q '^PROP MtkChipUnsupported' "$OUT/trace.7927off.txt"; then
  echo "hwtrace: MT7927 without boot-arg: $t hardware events (want 0) or properties missing" >&2; head -8 "$OUT/trace.7927off.txt" >&2; exit 1
fi
echo "hwtrace: MT7927 (14c3:7927) without mtk7927=1: report only, no hardware access"
# a wrong value is no opt-in either
hw "$OUT/trace.7927two.txt" --pcidev 7927 --chip 7927 --bootarg mtk7927=2
[ "$(grep -c -v '^PHASE \|^STEP \|^RESULT ' "$OUT/trace.7927two.txt" || true)" = 0 ] || { echo "hwtrace: mtk7927=2 touched the card" >&2; exit 1; }

# ASPM on (Link Control 0x0003): every driver-own request (CLR_OWN to LPCTL) is followed by a 3 ms wait, as mt76 d53ab629cff5
# does when ASPM is supported. Nothing else changes. Without the capability, or with ASPM off, there is no wait.
"$B/hwtrace" "$OUT/trace.aspm.txt" --lnkctl 3 --props
"$B/hwtrace" "$OUT/trace.aspmoff.txt" --lnkctl 0 --props
n=$(grep -c '^W 0x0e0010 0x00000002$' "$OUT/trace.txt" || true)
a=$(grep -c '^SLEEP 3ms$' "$OUT/trace.aspm.txt" || true)
k=$(grep -A1 '^W 0x0e0010 0x00000002$' "$OUT/trace.aspm.txt" | grep -c '^SLEEP 3ms$' || true)
if [ "$n" -lt 1 ] || [ "$a" != "$n" ] || [ "$k" != "$n" ] || grep -q '^SLEEP 3ms$' "$OUT/trace.txt" "$OUT/trace.aspmoff.txt" \
   || ! grep -q '^PROP MtkPcieLinkCtl 3$' "$OUT/trace.aspm.txt" || ! grep -q '^PROP MtkPcieLinkCtl 0$' "$OUT/trace.aspmoff.txt"; then
  echo "hwtrace: ASPM wait after CLR_OWN: $a waits for $n requests ($k directly after one), or no Link Control property" >&2; exit 1
fi
grep -v '^SLEEP 3ms$\|^PROP ' "$OUT/trace.aspm.txt" | cmp -s - "$OUT/trace.txt" || { echo "hwtrace: ASPM on changed more than the wait" >&2; exit 1; }
grep -v '^PROP ' "$OUT/trace.aspmoff.txt" | cmp -s - "$OUT/trace.txt" || { echo "hwtrace: ASPM off changed the MT7925 trace" >&2; exit 1; }
echo "hwtrace: ASPM on: $n driver-own requests, each followed by 3 ms; ASPM off and no capability: unchanged"

# a failed bring-up step says which one and with what answer, in the kernel log (--log turns the driver's IOLog lines into LOG lines)
"$B/hwtrace" "$OUT/trace.semheld.txt" --semget 0 --log
"$B/hwtrace" "$OUT/trace.semgood.txt" --log
"$B/hwtrace" "$OUT/trace.semdone.txt" --semget 1 --log
if ! grep -q '^STEP W3 fail: patch download' "$OUT/trace.semheld.txt" || ! grep -q '^LOG WTLWireless: patch download: semaphore get answered 0 ' "$OUT/trace.semheld.txt" \
   || grep -q '^LOG .*patch download' "$OUT/trace.semgood.txt" "$OUT/trace.semdone.txt" || ! grep -q '^STEP W3 pass' "$OUT/trace.semdone.txt"; then
  echo "hwtrace: bring-up failure log: a refused patch semaphore is not named, or a good run logs a failure" >&2
  grep '^STEP W3\|^LOG .*patch' "$OUT/trace.semheld.txt" | head -5 >&2; exit 1
fi
echo "hwtrace: patch semaphore refused: the failing step and the answer are logged; a good run and an already downloaded patch log no failure"

# quiesce (the restart path): the interrupt mask writes are read back before driver own (mt76 b0d32d743934 flushes the
# posted write the same way), and it sends the firmware no command: no patch semaphore release, no MCU restart
q=$(awk '/^PHASE shutdown$/{f=1} /^PHASE stop$/{f=0} f' "$OUT/trace.txt")
if ! printf '%s\n' "$q" | grep -A1 '^W 0x010188 0x00000000$' | grep -q '^R 0x010188 -> ' || [ "$(printf '%s\n' "$q" | grep -c '^MCU \|^FWDL ')" != 0 ] \
   || [ "$(printf '%s\n' "$q" | grep -c '^W 0x0e0010 0x00000002$')" != 1 ]; then
  echo "hwtrace: quiesce: the interrupt mask is not read back, or the firmware gets a command, or driver own is not asked once" >&2
  printf '%s\n' "$q" | head -8 >&2; exit 1
fi
echo "hwtrace: quiesce: interrupt masks read back, no firmware command, one driver-own request"

# the boot-arg changes nothing for an MT7925
hw "$OUT/trace.7925arg.txt" --bootarg mtk7927=1
cmp -s "$OUT/trace.txt" "$OUT/trace.7925arg.txt" || { echo "hwtrace: mtk7927=1 changed the MT7925 trace" >&2; exit 1; }
echo "hwtrace: MT7925 trace unchanged with mtk7927=1"

# opt-in run: whole bring-up, join and reload against the fake MT7927, checked against the Linux-derived golden sequence
hw "$OUT/trace.7927.txt" --pcidev 7927 --chip 7927 --bootarg mtk7927=1 --lnkctl 43 --props
if grep -q '^UNEXPECTED\|^CRASH' "$OUT/trace.7927.txt" || ! grep -q '^STEP W3 pass' "$OUT/trace.7927.txt" || ! grep -q '^RESULT up 1 ' "$OUT/trace.7927.txt"; then
  echo "hwtrace: MT7927 opt-in run failed" >&2; grep '^UNEXPECTED\|^CRASH\|^STEP\|^RESULT' "$OUT/trace.7927.txt" | head -12 >&2; exit 1
fi
python3 -I "$HW/golden.py" "$HW/golden-mt7927.txt" "$OUT/trace.7927.txt"
# ASPM L0s and L1 cleared in Link Control (0x43 -> 0x40), rings 6, 4 and 7 only, firmware named for MT6639, DBDC sent
grep -q '^PCI cfgw16 0x90 0x0040$' "$OUT/trace.7927.txt" || { echo "hwtrace: MT7927: ASPM not cleared" >&2; exit 1; }
if grep -q '^RING rx [0-3] ' "$OUT/trace.7927.txt" || [ "$(grep -c '^RING rx ' "$OUT/trace.7927.txt")" != 6 ]; then
  echo "hwtrace: MT7927: unexpected RX rings" >&2; grep '^RING rx' "$OUT/trace.7927.txt" >&2; exit 1
fi
grep -q '^PROP MtkFwPatchSha256 7a5aacf68ed8526c1d94ba962f84046496b3909562decf8bb690cfbd8de5b65e$' "$OUT/trace.7927.txt" || { echo "hwtrace: MT7927: wrong patch firmware" >&2; exit 1; }
grep -q '^PROP MtkW4Dbdc 0$' "$OUT/trace.7927.txt" || { echo "hwtrace: MT7927: DBDC command missing" >&2; exit 1; }
grep -q '^MCU uni cid 0x28 ' "$OUT/trace.7927.txt" || grep -q '^MCU uni cid 40 ' "$OUT/trace.7927.txt" || { echo "hwtrace: MT7927: no UNI command 0x28" >&2; exit 1; }
echo "hwtrace: MT7927 opt-in run: join and reload ok, golden sequence, ASPM off, rings 6/4/7, MT6639 firmware, DBDC"
# the other CHIPID words boards report are taken, an unknown one is not
hw "$OUT/trace.7927alt.txt" --pcidev 7927 --chip 7927 --chipid 6639 --bootarg mtk7927=1 --props
grep -q '^STEP W3 pass' "$OUT/trace.7927alt.txt" && grep -q '^PROP MtkChipIdRaw ' "$OUT/trace.7927alt.txt" || { echo "hwtrace: MT7927 with CHIPID 6639 did not come up" >&2; exit 1; }
hw "$OUT/trace.7927bad.txt" --pcidev 7927 --chip 7927 --chipid 7925 --bootarg mtk7927=1 --props
if grep -q '^STEP W2' "$OUT/trace.7927bad.txt" || ! grep -q '^PROP MtkChipUnsupported chip id does not match' "$OUT/trace.7927bad.txt" || grep -q '^W 0x0d' "$OUT/trace.7927bad.txt"; then
  echo "hwtrace: MT7927 with a wrong CHIPID went on" >&2; exit 1
fi
echo "hwtrace: MT7927 CHIPID words: 6639 taken, 7925 refused before any DMA setup"

# with the older MtkWlan class in the kernel the core must leave the card alone and say why
hw "$OUT/trace.oldset.txt" --oldset --props
t=$(grep -c '^W \|^R \|^MCU \|^FWDL ' "$OUT/trace.oldset.txt" || true)
if [ "$t" != 0 ] || ! grep -q 'MtkConflict' "$OUT/trace.oldset.txt"; then
  echo "hwtrace: old kext set present: $t hardware events (want 0) or no MtkConflict" >&2; head -5 "$OUT/trace.oldset.txt" >&2; exit 1
fi
echo "hwtrace: older MtkWlan class present: no hardware access, MtkConflict published"

# every wait of the scenario (scan, join, country change) must finish; with a budget of one tick they cannot, and the trace must say so
hw "$OUT/trace.short.txt" --maxticks 1
for w in scan join country; do
  grep -q "^UNEXPECTED $w .*did not finish\|^UNEXPECTED $w did not finish" "$OUT/trace.short.txt" || { echo "hwtrace: a $w wait that cannot finish is not reported" >&2; exit 1; }
done
echo "hwtrace: waits that do not finish are reported (scan, join, country change)"

# a trace line is never cut (the buffer of hw_trace was 512 bytes)
hw "$OUT/trace.long.txt" --longline
[ "$(grep '^LONGLINE ' "$OUT/trace.long.txt" | awk '{print length($0)}')" = 709 ] || { echo "hwtrace: a long trace line was cut" >&2; exit 1; }
echo "hwtrace: long trace lines are kept whole"

# the usage line names every option that main() reads
python3 -I - "$HW/trace_main.cpp" <<'PY' || { echo "hwtrace: the usage line of trace_main.cpp lacks an option" >&2; exit 1; }
import re, sys
t = open(sys.argv[1], encoding='utf-8').read()
used = re.search(r'"usage: .*?\);', t, re.S).group(0)
opts = set(re.findall(r'strcmp\(argv\[i\], "(--[a-z0-9]+)"\)', t))
missing = sorted(o for o in opts if o not in used)
if missing or not opts:
    print('not in the usage line: ' + ' '.join(missing), file=sys.stderr)
    sys.exit(1)
PY

# The shims take the DMA address width and the physical mask but do not look at them, so the request is checked in the source:
# a 32 bit address space and a physical mask below 4 GB (the card has 32 bit DMA addressing). Checked here and, with changed copies, below.
dma_check() {
    python3 -I - "$1" <<'PY'
import re, sys
t = re.sub(r'\s+', ' ', open(sys.argv[1], encoding='utf-8').read())
w = re.findall(r'IODMACommand::withSpecification\(\s*[^,]+,\s*(\d+)\s*,', t)
m = re.findall(r'inTaskWithPhysicalMask\([^;]*?,\s*(0[xX][0-9a-fA-F]+)(?:ULL|UL|ull)?\s*\)', t)
ok = bool(w and m) and all(int(x) == 32 for x in w) and all(int(x, 16) < (1 << 32) for x in m)
sys.exit(0 if ok else 1)
PY
}
DMA=""
for f in "$MAIN/src/core/MtkDma.cpp" "$MAIN/src/MtkDma.cpp" "$MAIN/MtkDma.cpp"; do [ -f "$f" ] && { DMA="$f"; break; }; done
[ -n "$DMA" ] || { echo "hwtrace: MtkDma.cpp not found" >&2; exit 1; }
dma_check "$DMA" || { echo "hwtrace: the driver no longer asks for 32 bit DMA ($DMA)" >&2; exit 1; }
sed 's/withSpecification(kIODMACommandOutputHost64, 32,/withSpecification(kIODMACommandOutputHost64, 64,/' "$DMA" > "$OUT/MtkDma.64bit.cpp"
sed 's/0x00000000FFFFF000ULL/0xFFFFFFFFFFFFF000ULL/' "$DMA" > "$OUT/MtkDma.nomask.cpp"
{ cat "$DMA"; echo '// extra: IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0, 0);'; } > "$OUT/MtkDma.second.cpp"
for c in 64bit nomask second; do
  if cmp -s "$DMA" "$OUT/MtkDma.$c.cpp"; then echo "hwtrace: the DMA check test case $c changed nothing" >&2; exit 1; fi
  if dma_check "$OUT/MtkDma.$c.cpp"; then echo "hwtrace: the DMA width check did not see the $c change" >&2; exit 1; fi
done
echo "hwtrace: DMA request checked in the source: 32 bit address space, physical mask below 4 GB"

# The chip table: invariants over every row (identity, firmware blobs, fixed map, RX rings, prefetch, reset path, capabilities)
bash "$HW/chips.sh" "$MAIN" | sed 's/^/hwtrace: /'

# The card is gone while the rings are set up (hwStart, accesses 40 to 74): every read is all ones, dma_idx too. The ring index
# must not be taken from that register, or rxArm writes descriptors at 0xffff. The run must end without a crash. The twin: a
# card that never goes away must bring the driver up as before.
for n in 40 41 57 74; do
  rc=0; "$B/hwtrace" "$OUT/trace.gone$n.txt" --gone $n >/dev/null 2>&1 || rc=$?
  if [ $rc != 0 ] || grep -q '^CRASH' "$OUT/trace.gone$n.txt"; then
    echo "hwtrace: the driver crashed with the card gone after $n register accesses (rc $rc): $(grep -m1 '^CRASH' "$OUT/trace.gone$n.txt")" >&2; exit 1
  fi
done
"$B/hwtrace" "$OUT/trace.notgone.txt" --gone 100000 >/dev/null 2>&1 && grep -q '^CHECK up 1 ' "$OUT/trace.notgone.txt" || { echo "hwtrace: a card that stays on the bus no longer comes up" >&2; exit 1; }
echo "hwtrace: card gone during ring setup: no crash at 4 points; a card that stays: up"

# Fault injection. Every allocation, wait and firmware reply of the bring-up fails once, and from every 7th register access
# on the card is gone (every read all ones). A case passes when the driver stops and says so, recovers, notices, or is in
# fault-accepted.txt with a reason. "--stride 1" runs every gone point and also checks the list for stale entries (about four minutes); this run takes about 90 s.
if command -v timeout >/dev/null 2>&1; then STMO="timeout 900"; elif command -v gtimeout >/dev/null 2>&1; then STMO="gtimeout 900"; else STMO=""; fi
$STMO "$B/hwtrace" --sweep "$HW/fault-accepted.txt" --stride 7 | sed -n '/^fault sweep: /p; /^FAIL /p; /^stale entry/p' | sed 's/^/hwtrace: /' | tee "$OUT/sweep.txt"
[ "$(tail -1 "$OUT/sweep.txt" | grep -c ' 0 failed, stale list entries not checked;')" = 1 ] || { echo "hwtrace: the fault sweep failed (list: $OUT/sweep.txt)" >&2; exit 1; }
