#!/usr/bin/env python3
# <wtl> project: wtlwireless | file: tools/native-refused.py | author: watchthelight </wtl>
# SPDX-License-Identifier: ISC
"""List the requests of macOS that the native front end refuses.

  ioreg -r -c WTLWirelessNative -l -w0 > before.txt
  (click the network that does not join)
  ioreg -r -c WTLWirelessNative -l -w0 > after.txt
  python3 tools/native-refused.py before.txt after.txt

With one file it lists every refused request since the start, with two only those that are new or were asked more often.

No special build is needed. The driver counts every request it is asked for in the property MtkNativeCalls ("I:1c=1" is
request 0x1c, once), and commandAllowed() in src/native/WTLWirelessNative.cpp says which ones it answers. The tool reads that
list from this checkout, so use the checkout of the version that ran. The driver writes the property again when a request is
new and when a count reaches 2, 4, 8 and so on: a new request always shows, a count is a lower bound.
"""
import argparse
import os
import re
import sys

SOURCE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'native', 'WTLWirelessNative.cpp')
# from apple80211_ioctl.h (MacKernelSDK); the last three from Apple's driver on macOS 26
NAMES = {0x1c: 'LOCALE', 0x55: 'IE', 0xbf: 'OFFLOAD_ARP', 0xc0: 'OFFLOAD_NDP', 0xcf: 'CHANNELS_INFO', 0xd8: 'ROAM_PROFILE',
         0xff: 'BTCOEX_PROFILE', 0x103: 'MAX_NSS_FOR_AP', 0x161: 'NSS', 0x15a: 'BEACON_INFO', 0x167: 'HW_ADDR', 0x216: 'PLATFORM_CONFIG'}


def fail(text):
    print('native-refused: ' + text, file=sys.stderr)
    sys.exit(2)


def allowed(path, sequoia):
    """The request numbers in commandAllowed(). The lines between #if defined(MTK_ABI_SEQUOIA) and #endif count on Sequoia only."""
    with open(path, encoding='utf-8') as f:
        text = f.read()
    m = re.search(r'\nbool commandAllowed\(int cmd\) \{\n(.*?)\n\}\n', text, re.S)
    if not m:
        fail('no commandAllowed() in ' + path)
    body = re.sub(r'#if defined\(MTK_ABI_SEQUOIA\)\n(.*?)#endif', r'\1' if sequoia else '', m.group(1), flags=re.S)
    got = {int(x, 16) for x in re.findall(r'\bcase (0x[0-9a-f]+):', body)}
    if not got:
        fail('no request in commandAllowed() in ' + path)
    return got


def read(path):
    """({request: count}, calls that found no room, version) of the last MtkNativeCalls in a dump."""
    with open(path, encoding='utf-8', errors='replace') as f:
        text = f.read()
    lines = re.findall(r'"MtkNativeCalls" = "([^"]*)"', text)
    if not lines:
        fail('no MtkNativeCalls in %s (is the native front end running? ioreg needs -l -w0)' % path)
    calls = {int(i, 16): int(n) for i, n in re.findall(r'\bI:([0-9a-f]+)=(\d+)', lines[-1])}
    lost = re.search(r'\boverflow=(\d+)', lines[-1])
    version = re.findall(r'"MtkNativeVersion" = "([^"]*)"', text)
    return calls, int(lost.group(1)) if lost else 0, version[-1] if version else 'unknown'


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('dump', nargs='+', help='one or two outputs of ioreg')
    p.add_argument('--sequoia', action='store_true', help='the dump is from macOS 15')
    p.add_argument('--source', default=SOURCE, help='WTLWirelessNative.cpp of the version that ran')
    a = p.parse_args()
    if len(a.dump) > 2:
        fail('one or two dumps, not %d' % len(a.dump))
    ok = allowed(a.source, a.sequoia)
    now, lost, version = read(a.dump[-1])
    old = read(a.dump[0])[0] if len(a.dump) == 2 else {}
    if any(now.get(i, 0) < n for i, n in old.items()):
        fail('the second dump is older than the first, or from another start')
    print('driver ' + version)
    rows = [i for i in sorted(now) if i not in ok and now[i] > old.get(i, 0)]
    for i in rows:
        note = '' if len(a.dump) == 1 else '  new' if i not in old else '  was %d' % old[i]
        print(('%-6s %3d  %s%s' % (hex(i), now[i], NAMES.get(i, ''), note)).rstrip())
    if not rows:
        print('no refused request' + (' is new or was asked more often' if old else ''))
    if lost:
        print('the table of the driver was full: %d calls are not in it' % lost)


if __name__ == '__main__':
    main()
