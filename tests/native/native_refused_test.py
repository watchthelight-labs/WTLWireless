#!/usr/bin/env python3
# <wtl> project: wtlwireless | file: tests/native/native_refused_test.py | author: watchthelight </wtl>
# SPDX-License-Identifier: ISC
# Host test of tools/native-refused.py with the MtkNativeCalls line of a real start (2026-10-18, macOS 26.7.1) and with bad input.
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..'))
TOOL = os.path.join(ROOT, 'tools', 'native-refused.py')
fails = 0

BOOT = ('I:216=1 I:2c=1 C:2c=1 I:2b=49 C:2b=49 I:33=8 C:33=8 I:1c=1 B:c02c6938=115 W:0=47 I:c=77 C:c=77 B:c0206944=1 E:1=1 '
        'B:80206910=3 B:80206931=5 I:5=1 S:226=1 I:200=1 S:200=1 I:1d5=2 S:1d5=2 I:13=314 C:13=313 B:c120693f=1 B:c020693f=1 '
        'I:cf=88 B:8020690c=1 B:c331693d=1 I:16b=3 S:16b=3 C:80000013=1 I:f=512 S:1db=512 I:1b=22 S:1dd=22 I:c0=1 I:4=18 '
        'S:1d7=18 I:55=1 I:bf=1 I:1b9=50 I:10=8 S:1dc=8 I:ff=25 I:103=4 I:39=6 I:161=6 I:8=6 S:1da=6')

def check(name, ok, detail=''):
    global fails
    print('%s %s%s' % ('ok  ' if ok else 'FAIL', name, (': ' + detail) if detail and not ok else ''))
    if not ok:
        fails += 1

def dump(line):
    return '  | |   "MtkNativeVersion" = "0.15.5"\n  | |   "MtkNativeCalls" = "%s"\n  | |   "MtkNativeRejected" = 193\n' % line

def run(*texts, args=()):
    with tempfile.TemporaryDirectory() as d:
        files = []
        for i, t in enumerate(texts):
            files.append(os.path.join(d, 'dump%d.txt' % i))
            with open(files[-1], 'w', encoding='utf-8') as f:
                f.write(t)
        p = subprocess.run([sys.executable, '-I', TOOL, *args, *files], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
        return p.returncode, p.stdout

def ids(out):
    return [l.split()[0] for l in out.splitlines() if l.startswith('0x')]

def main():
    rc, out = run(dump(BOOT))
    check('one dump: the refused requests, and only they', rc == 0 and ids(out) == ['0x1c', '0x55', '0xbf', '0xc0', '0xcf', '0xff', '0x103', '0x161', '0x216'], out)
    check('one dump: number, count and name in one row', '0xcf    88  CHANNELS_INFO' in out, out)
    check('one dump: the version of the driver', '0.15.5' in out, out)
    rc, out = run(dump(BOOT + ' I:167=1'))
    check('0x167 is refused on Tahoe', rc == 0 and '0x167' in ids(out), out)
    rc, out = run(dump(BOOT + ' I:167=1'), args=('--sequoia',))
    check('0x167 is answered on Sequoia', rc == 0 and '0x167' not in ids(out), out)

    later = BOOT.replace('I:cf=88', 'I:cf=128').replace('I:13=314', 'I:13=512') + ' I:1fa=1'
    rc, out = run(dump(BOOT), dump(later))
    check('two dumps: only what is new or grew', rc == 0 and ids(out) == ['0xcf', '0x1fa'], out)
    check('two dumps: the new one is marked', any(l.startswith('0x1fa') and 'new' in l for l in out.splitlines()), out)
    rc, out = run(dump(BOOT), dump(BOOT))
    check('two equal dumps: nothing, and it says so', rc == 0 and ids(out) == [] and 'no refused request' in out, out)
    rc, out = run(dump(later), dump(BOOT))
    check('second dump older than the first: refused', rc == 2 and 'older' in out, out)

    rc, out = run('no such property\n')
    check('a dump without the property: an error, no empty list', rc == 2 and 'MtkNativeCalls' in out, out)
    rc, out = run(dump(BOOT + ' overflow=3'))
    check('a full table: the reader is told', rc == 0 and '3 calls' in out, out)
    rc, out = run(dump(BOOT) + dump(BOOT + ' I:1fa=1'))
    check('two copies in one dump: the last one counts', rc == 0 and '0x1fa' in ids(out), out)
    return fails

if __name__ == '__main__':
    sys.exit(1 if main() else 0)
