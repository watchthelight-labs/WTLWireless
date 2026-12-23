#!/usr/bin/env python3
# <wtl> project: wtlwireless | file: tests/bt/plist_ids_test.py | author: watchthelight </wtl>
# SPDX-License-Identifier: ISC
# The USB ids in src/bt/Info.plist against the "Additional MediaTek MT7925 Bluetooth devices" block of Linux
# drivers/bluetooth/btusb_main.c (master, checked 2026-12). The plist must hold every id of that block, plus the ids listed in
# EXTRA, and nothing else. When Linux adds an id, this test fails until the plist and LINUX are updated together.
import os, plistlib, sys

LINUX = {
    (0x0489, i) for i in (0xe111, 0xe113, 0xe118, 0xe11e, 0xe124, 0xe139, 0xe13a, 0xe0fa, 0xe10f, 0xe110, 0xe116,
                          0xe14e, 0xe14f, 0xe150, 0xe151)
} | {
    (0x13d3, i) for i in (0x3588, 0x3602, 0x3603, 0x3604, 0x3608, 0x3609, 0x3613, 0x3625, 0x3627, 0x3628, 0x3630, 0x3631)
} | {(0x0e8d, 0x8c38), (0x2c7c, 0x7009)}
EXTRA = {(0x0e8d, 0x0717)}   # the AMD RZ717 card on AM5 boards; not in Linux, reported working here

def plist_ids(plist):
    ids = []
    for name, p in plist['IOKitPersonalities'].items():
        if p.get('IOClass') != 'WTLWirelessBt':
            continue
        for pid in p['idProductArray']:
            ids.append((p['idVendor'], pid))
    return ids

def compare(ids, linux=LINUX, extra=EXTRA):
    have = set(ids)
    return sorted((linux | extra) - have), sorted(have - linux - extra), len(ids) - len(have)

def main():
    fails = 0
    def check(name, ok, detail=''):
        nonlocal fails
        print('%s %s%s' % ('ok  ' if ok else 'FAIL', name, (': ' + detail) if detail and not ok else ''))
        fails += 0 if ok else 1
    fmt = lambda l: ' '.join('%04X:%04X' % x for x in l)
    # the comparison must catch a missing id, a surprise id and a duplicate, and stay quiet on the exact set
    exact = sorted(LINUX | EXTRA)
    check('sample: the exact set is quiet', compare(exact) == ([], [], 0))
    check('sample: a missing id is reported', compare(exact[1:])[0] == [exact[0]])
    check('sample: a surprise id is reported', compare(exact + [(0x1234, 1)])[1] == [(0x1234, 1)])
    check('sample: a duplicate is reported', compare(exact + [exact[0]])[2] == 1)
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'src', 'bt', 'Info.plist')
    with open(path, 'rb') as f:
        ids = plist_ids(plistlib.load(f))
    missing, extra, dups = compare(ids)
    check('Info.plist: every id of the Linux MT7925 block is matched', not missing, fmt(missing))
    check('Info.plist: no id outside the Linux block and the known extras', not extra, fmt(extra))
    check('Info.plist: no id twice', dups == 0)
    return fails

if __name__ == '__main__':
    sys.exit(1 if main() else 0)
