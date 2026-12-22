#!/bin/bash
# <wtl> project: wtlwireless | file: tests/run.sh | author: watchthelight </wtl>
# Host tests for the WPA2 code of WTLWireless (MtkCrypto.c, MtkSupp.c), the link supervisor (MtkSuper.c) and the channel switch
# parser (MtkCsa.c). Builds with the host clang (not the kext
# flags) with UBSan, runs the vectors and the simulated handshake, then compares the values the C code printed
# with the independent Python oracle (oracle.py). Writes only to ../out/tests/.
# AddressSanitizer is not used: its runtime dies with SIGILL even on an empty program on this Legion (2026-10-16).
set -euo pipefail
cd "$(dirname "$0")"
OUT=../out/tests
mkdir -p "$OUT"
clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
  mtk_wpa_test.c ../src/core/MtkCrypto.c ../src/core/MtkSupp.c -o "$OUT/mtk_wpa_test"
clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
  mtk_super_test.c ../src/core/MtkSuper.c -o "$OUT/mtk_super_test"
clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer   mtk_rxdrop_test.c -o "$OUT/mtk_rxdrop_test"
clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
  mtk_pn_test.c -o "$OUT/mtk_pn_test"
clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
  mtk_csa_test.c ../src/core/MtkCsa.c -o "$OUT/mtk_csa_test"
"$OUT/mtk_rxdrop_test" || exit 1
"$OUT/mtk_pn_test" || exit 1
"$OUT/mtk_super_test" || exit 1
"$OUT/mtk_csa_test" || exit 1
"$OUT/mtk_wpa_test" | tee "$OUT/result.txt"
python3 -I oracle.py > "$OUT/oracle.txt"
bad=0
# the shipped plist joins no open network by itself: the list is empty until the user adds a name
python3 -I - ../src/core/Info.plist <<'PYEOF' || { echo "FAIL plist: MtkAutoOpenSsids is not empty"; bad=1; }
import plistlib, sys
p = plistlib.load(open(sys.argv[1], "rb"))
lists = [v["MtkAutoOpenSsids"] for v in p["IOKitPersonalities"].values() if "MtkAutoOpenSsids" in v]
sys.exit(0 if lists and all(l == [] for l in lists) else 1)
PYEOF
[ $bad = 0 ] && echo "ok   plist: no open network is joined by default"
# one version in the Makefile (kmod_info) and both Info.plist keys, so kextstat shows what the release says
python3 -I - ../Makefile ../src/core/Info.plist <<'PYEOF' || { echo "FAIL version: Makefile and Info.plist differ"; bad=1; }
import plistlib, re, sys
mk = re.search(r"^KEXT_VERSION\s*:=\s*(\S+)", open(sys.argv[1]).read(), re.M).group(1)
p = plistlib.load(open(sys.argv[2], "rb"))
sys.exit(0 if p["CFBundleVersion"] == mk == p["CFBundleShortVersionString"] else 1)
PYEOF
[ $bad = 0 ] && echo "ok   version: Makefile and Info.plist agree"
while read -r name val; do
  got=$(sed -n "s/^oracle-check $name //p" "$OUT/result.txt")
  if [ "$got" = "$val" ]; then echo "ok   oracle $name"; else echo "FAIL oracle $name: C $got, Python $val"; bad=1; fi
done < "$OUT/oracle.txt"
[ $bad = 0 ] && echo "oracle: all values agree"
exit $bad
