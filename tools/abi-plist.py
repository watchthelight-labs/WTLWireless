#!/usr/bin/env python3
# <wtl> project: wtlwireless | file: tools/abi-plist.py | author: watchthelight </wtl>
# SPDX-License-Identifier: ISC
# Replace the MtkNativeAbi allow-list of a built kext's Info.plist with the builds whose headers the binary was compiled
# against. build.sh calls it for a Sequoia build (abi/24H*/): the source Info.plist lists the Tahoe builds, and a binary built
# against the 24H32 headers must never engage on Tahoe (or the reverse).
#   abi-plist.py OUT/Info.plist abi/24H32/abi.json [more abi.json ...]
#   abi-plist.py OUT/Info.plist --same-as abi/24H32
# --same-as lists the given build plus every sibling abi/<build>/ of the same generation (same first two characters) whose
# generated headers and stub file are the same as the given one's, apart from the provenance comments and the build name in
# the static_assert messages, and whose class sizes are equal: one binary then serves all of them.
import json
import os
import plistlib
import re
import sys


def entry(path):
    a = json.load(open(path))
    if not a.get('xnu', '').startswith('xnu-'):
        # a short kernel string such as "Darwin Kernel Version 24.6.0" would let every 24.6.x kernel through
        sys.exit('FAIL: %s has no xnu tag; put the full `uname -v` of that build into the dump\'s kernel_version' % path)
    return {'Build': a['build'], 'Xnu': a['xnu'], 'Sizes': {k: int(v) for k, v in sorted(a['sizes'].items())}}


def normalised(d, build):
    """Generated text of an abi/<build>/ directory with what differs between identical layouts taken out."""
    out = {}
    for fn in sorted(os.listdir(d)):
        if not (fn.endswith('.h') or fn == 'iface_stubs.inc'):
            continue
        lines = []
        for line in open(os.path.join(d, fn)):
            if line.startswith('// <wtl>') or line.startswith('// GENERATED'):
                continue
            lines.append(re.sub(r'\(%s\)' % re.escape(build), '(BUILD)', line))
        out[fn] = ''.join(lines)
    return out


def same_family(ref_dir):
    ref_dir = ref_dir.rstrip('/')
    ref = json.load(open(os.path.join(ref_dir, 'abi.json')))
    base = normalised(ref_dir, ref['build'])
    root = os.path.dirname(ref_dir) or '.'
    found = [os.path.join(ref_dir, 'abi.json')]
    for name in sorted(os.listdir(root)):
        d = os.path.join(root, name)
        aj = os.path.join(d, 'abi.json')
        if d == ref_dir or name[:2] != ref['build'][:2] or not os.path.exists(aj):
            continue
        other = json.load(open(aj))
        if other.get('sizes') == ref.get('sizes') and normalised(d, other['build']) == base:
            found.append(aj)
        else:
            print('MtkNativeAbi: %s left out, its headers differ from %s' % (name, ref['build']))
    return found


def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__ or 'usage: abi-plist.py Info.plist abi.json...')
    plist = argv[0]
    with open(plist, 'rb') as f:
        p = plistlib.load(f)
    if argv[1] == '--same-as':
        jsons = same_family(argv[2])
    else:
        jsons = argv[1:]
    builds = [entry(a) for a in jsons]
    for pers in p.get('IOKitPersonalities', {}).values():
        if 'MtkNativeAbi' in pers:
            pers['MtkNativeAbi']['Builds'] = builds
    with open(plist, 'wb') as f:
        plistlib.dump(p, f)
    print('MtkNativeAbi: %s' % ', '.join('%s (%s)' % (b['Build'], b['Xnu']) for b in builds))


if __name__ == '__main__':
    main(sys.argv[1:])
