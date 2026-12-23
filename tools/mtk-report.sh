#!/bin/bash
# <wtl> project: wtlwireless | file: tools/mtk-report.sh | author: watchthelight </wtl>
# Collect what a bug report about WTLWireless (or the older MtkWlan / MtkWlanNative kexts) needs into one archive on the Desktop.
#   bash mtk-report.sh [--no-redact] [--minutes N]
# No sudo needed; files are created private (umask 077) and slow commands are cut off by a time limit (tmo). Panic report
# files are listed by name and date only. Unless --no-redact is given, tools/mtk-redact.py (python3, 3.9 or newer) replaces MAC
# addresses, network names, host and user names, serial numbers and UUIDs by placeholders. The raw files sit in a separate
# private folder and only the redacted copy goes into the archive folder; if python3 or the redaction fails, no archive is made
# and the exit status is not 0. The archive never contains keys or passphrases (the driver keeps none in ioreg).
# Attach the .tar.gz to a GitHub issue.
set -u
umask 077     # the work folders and the archive are for the tester (and whoever they send it to) only
REDACT=1; MIN=30
while [ $# -gt 0 ]; do case "$1" in --no-redact) REDACT=0;; --minutes) MIN=$2; shift;; *) echo "unknown option $1"; exit 2;; esac; shift; done
HERE=$(cd "$(dirname "$0")" && pwd)
if [ "$REDACT" = 1 ]; then
  # the macOS stub of python3 (no command line tools yet) opens an install dialog and exits with an error
  if ! python3 -c 'import sys; sys.exit(0 if sys.version_info >= (3, 9) else 1)' >/dev/null 2>&1 || [ ! -f "$HERE/mtk-redact.py" ]; then
    echo "mtk-report: the redaction needs python3 (3.9 or newer) and tools/mtk-redact.py beside this script; no report made." >&2
    echo "Install the command line tools (xcode-select --install) and run this again, or use --no-redact to keep names and MAC addresses." >&2
    exit 1
  fi
fi
OUT=${TMPDIR:-/tmp}/mtk-report-$(date +%Y%m%d-%H%M%S)
RAW=
# whatever is not the finished archive goes when the script ends, however it ends
trap 'rm -rf "$OUT" "$RAW"' EXIT
trap 'exit 1' INT TERM
if [ "$REDACT" = 1 ]; then RAW=$(mktemp -d "${TMPDIR:-/tmp}/mtk-raw.XXXXXX") || exit 1; W=$RAW; else mkdir -p "$OUT" && W=$OUT || exit 1; fi
step() { echo "  $1"; }
# tmo SECONDS command [args]: run the command, kill it after SECONDS (macOS ships no timeout(1)). A background watchdog sleeps,
# then sends TERM and, two seconds later, KILL. Output and exit status are the command's; a kill leaves a note on stderr.
tmo() {
  _s=$1; shift
  "$@" &
  _p=$!
  ( sleep "$_s"; kill "$_p" 2>/dev/null; sleep 2; kill -9 "$_p" 2>/dev/null ) >/dev/null 2>&1 &
  _w=$!
  { wait "$_p"; } 2>/dev/null; _r=$?
  pkill -P "$_w" 2>/dev/null; kill "$_w" 2>/dev/null; { wait "$_w"; } 2>/dev/null
  if [ "$_r" -eq 143 ] || [ "$_r" -eq 137 ]; then echo "[stopped after ${_s}s: $1]" >&2; fi
  return "$_r"
}
echo "collecting"
step "system";        { sw_vers; printf "kern.osversion:\t%s\n" "$(sysctl -n kern.osversion 2>/dev/null)"; uname -a; sysctl -n kern.bootargs; } > "$W/system.txt" 2>&1
step "pci";           tmo 30 ioreg -r -c IOPCIDevice -l -w0 2>/dev/null | grep -B2 -A30 '"vendor-id" = <c314' | grep -E 'IOName|vendor-id|device-id|subsystem|revision-id|pcidebug|IOPCIExpressLinkStatus|name"' > "$W/pci-mediatek.txt" 2>&1
step "kexts";         tmo 30 kextstat 2>/dev/null | grep -E 'watchthelight|Mtk|IO80211|IOSkywalk' > "$W/kextstat.txt"; for k in WTLWireless WTLWireless.Native WTLWireless.Bt MtkWlan MtkWlanNative MtkBt; do tmo 30 kmutil showloaded --bundle-identifier org.watchthelight.$k 2>/dev/null; done >> "$W/kextstat.txt" 2>&1
step "ioreg";         for c in WTLWireless WTLWirelessEth WTLWirelessNative WTLWirelessNativeIf WTLWirelessBt MtkWlan MtkWlanEth MtkWlanNative MtkWlanNativeIf MtkBt; do tmo 30 ioreg -r -c $c -l -w0 2>/dev/null > "$W/ioreg-$c.txt"; [ -s "$W/ioreg-$c.txt" ] || rm -f "$W/ioreg-$c.txt"; done
step "interfaces";    { tmo 20 ifconfig -a; echo; tmo 20 netstat -rn; echo; tmo 20 networksetup -listallhardwareports; echo; tmo 20 networksetup -listnetworkserviceorder; } > "$W/network.txt" 2>&1
step "mtkwifi";       { command -v mtkwifi >/dev/null && mtkwifi status --json; command -v mtkwifi >/dev/null && mtkwifi list; } > "$W/mtkwifi.txt" 2>&1
step "wifi profile";  tmo 90 system_profiler SPAirPortDataType > "$W/airport-profile.txt" 2>&1
step "kernel log";    tmo 120 log show --last "${MIN}m" --predicate 'process == "kernel" AND (eventMessage CONTAINS "WTLWireless" OR eventMessage CONTAINS "Mtk" OR eventMessage CONTAINS "80211")' --style compact > "$W/kernel-log.txt" 2>&1
step "wifi daemons";  tmo 120 log show --last "${MIN}m" --info --predicate 'process == "airportd" OR process == "wifid" OR process == "WiFiAgent" OR subsystem BEGINSWITH "com.apple.wifi" OR (subsystem == "com.apple.IPConfiguration" AND eventMessage CONTAINS "en")' --style compact > "$W/wifi-daemons.txt" 2>&1
# Names, dates and counts only, no panic text: stat prints the file name and its date (no owner), nvram output is only counted.
step "panic inventory"
{
  echo "kernel panic report files in /Library/Logs/DiagnosticReports (newest five, names and dates only):"
  ls -t /Library/Logs/DiagnosticReports/*.panic /Library/Logs/DiagnosticReports/Kernel-*.panic 2>/dev/null | awk '!seen[$0]++' | head -5 |
    while read -r f; do stat -f '%Sm  %N' -t '%Y-%m-%d %H:%M' "$f"; done
  echo
  echo "NVRAM lines mentioning aapl,panic-info (count only, contents not read): $(tmo 20 nvram -p 2>/dev/null | grep -c aapl,panic-info)"
  echo
  echo "last reboot shutdown (newest ten):"
  tmo 20 last reboot shutdown 2>&1 | head
} > "$W/panic-inventory.txt" 2>&1
if [ "$REDACT" = 1 ]; then
  step "redacting MAC addresses, network names, host and user names, serial numbers and UUIDs"
  if ! python3 "$HERE/mtk-redact.py" "$RAW" "$OUT"; then
    echo "mtk-report: the redaction failed; no archive was made and the raw files were removed." >&2
    exit 1
  fi
  rm -rf "$RAW"; RAW=
fi
A=~/Desktop/$(basename "$OUT").tar.gz
if ! tar -czf "$A" -C "$(dirname "$OUT")" "$(basename "$OUT")"; then
  rm -f "$A"; echo "mtk-report: could not write $A" >&2; exit 1
fi
echo "report: $A"
echo "open an issue at github.com/watchthelight-labs/WTLWireless and attach it; say which card (PCI ids are in pci-mediatek.txt), which macOS build, and what you did"
