# <wtl> project: wtlwireless | file: tests/report/test_report.py | author: watchthelight </wtl>
"""Fixture test for tools/mtk-report.sh and tools/mtk-redact.py (runs on Linux; the macOS commands are stand-ins).

Every name, MAC address, serial number and UUID below is made up. The test builds a fake machine, runs the real script on
it, unpacks the archive and looks for each value in each spelling. It also checks that harmless text survives, that equal
values got equal placeholders, and that no archive is made when the redaction cannot run.
"""
import glob
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
SCRIPT = os.path.join(ROOT, 'tools', 'mtk-report.sh')
REDACT = os.path.join(ROOT, 'tools', 'mtk-redact.py')
OUT = os.path.join(ROOT, 'out', 'tests', 'report')

USER = 'jdoe_mac'
FULL = 'Jane Doe'
COMPUTER = "Jane Doe's MacBook Pro"
LOCAL = 'Jane-Does-MacBook-Pro'
SERIAL = 'F9XQ7TESTK1'
HW_UUID = '11112222-3333-4444-5555-666677778888'
VOL_UUID = 'AAAA1111-BBBB-2222-CCCC-3333DDDD4444'
MAC = ['d4', '5d', '64', '0a', '0b', '0c']
AP = ['10', '20', '30', '40', '50', '60']
HOME = 'Home WiFi 5G'
CAFE = 'Caf\u00e9 "Bar"'
LOBBY = 'Guest/Lobby'
NEIGH = 'Neighbor Net'
JP = '\u65e5\u672c\u8a9e\u30cd\u30c3\u30c8'
COTTAGE = 'Old Cottage WiFi'
SAVED = 'Saved Net 77'
UNLISTED = 'Unlisted Place'
FREE = 'Free Cafe'
ANOTHER = 'Another Net'
MYSTERY = 'Mystery'
SHA = '7a5aacf68ed8526c1d94ba962f84046496b3909562decf8bb690cfbd8de5b65e'

fails = []


def check(ok, what):
    print(('ok   ' if ok else 'FAIL ') + what)
    if not ok:
        fails.append(what)


def row(mark, name, ch, rssi, sec, age):
    return (mark.encode() + b' ' + name.encode('utf-8').ljust(32) + (' %3u %5d  %-24s %us' % (ch, rssi, sec, age)).encode() + b'\n')


def mac_forms(m):
    p = m
    f = [':'.join(p), '-'.join(p), ''.join(p), p[0] + p[1] + '.' + p[2] + p[3] + '.' + p[4] + p[5],
         ', '.join('0x' + x for x in p), ' '.join(p), ', '.join(str(int(x, 16)) for x in p),
         ':'.join(x.lstrip('0') or '0' for x in p)]
    return f + [x.upper() for x in f]


def fixtures(fix):
    def w(name, data):
        with open(os.path.join(fix, name), 'wb') as fh:
            fh.write(data if isinstance(data, bytes) else data.encode('utf-8'))

    mac = ':'.join(MAC)
    ap = ':'.join(AP)
    w('ioreg-platform.txt', '    | "IOPlatformSerialNumber" = "%s"\n    | "IOPlatformUUID" = "%s"\n' % (SERIAL, HW_UUID))
    w('ioreg-pci.txt', '    | "vendor-id" = <c3140000>\n    | "device-id" = <25790000>\n    | "IOName" = "pci14c3,7925"\n'
      '    | "pcidebug" = "3:0:0"\n')
    scan = ('%s/36/-50/wpa2; %s/6/-70/wpa2!; Guest?Lobby/11/-80/open; (hidden)/1/-90/open; 5G/40/-60/wpa2; %s/149/-72/wpa2; %s/1/-61/wpa2'
            % (HOME, CAFE.replace('\u00e9', '??'), NEIGH, '?' * 18))
    w('ioreg-core.txt',
      '+-o WTLWireless  <class WTLWireless, id 0x1000, registered, matched, active, busy 0 (5 ms), retain 8>\n'
      '  | {\n'
      '  |   "MtkState" = "W5 pass: associated to %s (ch 36, aid 1, wpa2, keys installed)"\n'
      '  |   "MtkTargetSsid" = "%s"\n'
      '  |   "MtkScan" = "%s"\n'
      '  |   "MtkAutoOpenSsids" = ("%s","%s")\n'
      '  |   "MtkMacAddr" = "%s"\n'
      '  |   "IOMACAddress" = <%s>\n'
      '  |   "local-mac-address" = <%s>\n'
      '  |   "serial-number" = <%s000000000000>\n'
      '  |   "MtkFwPatchSha256" = "%s"\n'
      '  |   "MtkW1Join" = "state 5 joins 1 fails 0 last 0 rejoins 0 authtx 1 assoctx 1 tries 0"\n'
      '  | }\n' % (HOME, HOME, scan, LOBBY, FREE, mac, ''.join(MAC), ''.join(MAC), SERIAL.encode().hex(), SHA))
    w('sw_vers.txt', 'ProductName:\t\tmacOS\nProductVersion:\t\t26.1\nBuildVersion:\t\t25B78\n')
    w('uname.txt', 'Darwin %s.local 25.1.0 Darwin Kernel Version 25.1.0: Thu Oct 30 2025; root:xnu-12377.41.6~2/RELEASE_X86_64 x86_64\n' % LOCAL)
    w('ifconfig.txt', 'lo0: flags=8049<UP,LOOPBACK,RUNNING,MULTICAST> mtu 16384\n\tinet6 ::1 prefixlen 128\n\tinet6 fe80::1%%lo0 prefixlen 64\n'
      'en0: flags=8863<UP,BROADCAST> mtu 1500\n\tether %s\n\tinet6 fe80::d65d:64ff:fe0a:b0c%%en0 prefixlen 64 scopeid 0x4\n'
      '\tinet6 2001:db8:abcd::1234 prefixlen 64\n\tinet 192.168.1.20 netmask 0xffffff00 broadcast 192.168.1.255\n' % mac)
    w('netstat.txt', 'Destination        Gateway            Flags  Netif\ndefault            %s  UGScg  en0\n'
      '192.168.1.1        %s   UHLWIir en0\n224.0.0.251        1:0:5e:0:0:fb      UHmLWI en0\n'
      'ff02::fb           33:33:0:0:0:fb     UHmLWI en0\nbroadcast          ff:ff:ff:ff:ff:ff  UHLWbI en0\n'
      'mine               %s  UHLWI en0\n' % (ap, ap, ':'.join(x.lstrip('0') or '0' for x in MAC)))
    w('networksetup-ports.txt', 'Hardware Port: Wi-Fi\nDevice: en0\nEthernet Address: %s\n\nHardware Port: Ethernet\nDevice: en1\n'
      'Ethernet Address: 02:aa:bb:cc:dd:ee\n' % mac)
    w('networksetup-pref.txt', 'Preferred networks on en0:\n\t%s\n\t%s\n' % (HOME, COTTAGE))
    w('networksetup-order.txt', '(1) Wi-Fi\n(Hardware Port: Wi-Fi, Device: en0)\n')
    w('diskutil.txt', '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict><key>VolumeUUID</key><string>%s</string>'
      '<key>DiskUUID</key><string>%s</string></dict></plist>\n' % (VOL_UUID, '9999AAAA-0000-1111-2222-BBBBCCCCDDDD'))
    w('mtkwifi-status.txt', '{"state":"connected","link_up":1,"ssid":"Caf\\u00c3\\u00a9 \\"Bar\\"","channel":6,"rssi":-70}\n')
    table = b'   %-32s %3s %5s  %-24s %s\n' % (b'SSID', b'ch', b'rssi', b'security', b'age')
    table = b'   SSID' + b' ' * 28 + b' ch  rssi  security                 age\n'
    table += row('>*', HOME, 36, -50, 'wpa2-psk', 3)
    table += row(' *', CAFE, 6, -70, 'wpa2-psk', 3)
    table += row('  ', LOBBY, 11, -80, 'open', 4)
    table += row('  ', '(hidden)', 1, -90, 'open', 4)
    table += row('  ', '5G', 40, -60, 'wpa2-psk', 5)
    table += row('  ', NEIGH, 149, -72, 'wpa2-psk tkip-group', 6)
    table += row('  ', JP, 1, -61, 'wpa2-psk', 6)
    table += b'* = this driver can join it (open, or WPA2-PSK CCMP with a saved key); > = current\n'
    w('mtkwifi-list.txt', table)
    w('mtkwifi-networks.txt', '1. %s (wpa2-psk)\n2. %s (wpa2-psk)\n' % (SAVED, HOME))
    w('airport.txt', 'Wi-Fi:\n\n      Software Versions:\n          CoreWLAN: 16.0\n      Interfaces:\n        en0:\n'
      '          Card Type: Wi-Fi\n          MAC Address: %s\n          Current Network Information:\n            %s:\n'
      '              PHY Mode: 802.11ac\n              Channel: 36\n          Other Local Wi-Fi Networks:\n            %s:\n'
      '              PHY Mode: 802.11n\n            %s:\n              PHY Mode: 802.11ac\n          Supported Channels: 36, 40\n'
      % (mac, HOME, COTTAGE, UNLISTED))
    kern = (
        '2026-12-22 10:00:00.1 kernel: WTLWireless: W5 joining %s (ch 36, wpa2, rssi -50)\n'
        '2026-12-22 10:00:00.2 kernel: WTLWireless: band 5G channel 36, firmware sha256 %s\n'
        '2026-12-22 10:00:00.3 kernel: WTLWireless: W 0x820e4000 0x0000ab12 rest 000102030405 ver 24.6.0\n'
        '2026-12-22 10:00:00.4 kernel: WTLWireless: if:setMacAddress %s -> 0, bssid %s\n'
        '2026-12-22 10:00:00.5 kernel: WTLWireless: hw addr bytes 0x%s\n'
        '2026-12-22 10:00:00.6 kernel: WTLWireless: hw addr list %s\n' %
        (HOME, SHA, mac, ap, ', 0x'.join(MAC), ', '.join(str(int(x, 16)) for x in MAC)))
    w('log-kernel.txt', kern)
    daemons = (
        '2026-12-22 10:00:01.1 airportd[123]: user: %s ssid "%s" bssid %s\n'
        '2026-12-22 10:00:01.2 airportd[123]: ssid=%s joined, SSID: "%s"\n'
        '2026-12-22 10:00:01.3 wifid[77]: /Users/%s/Library/Preferences/x.plist, host %s.local, name %s\n'
        '2026-12-22 10:00:01.4 wifid[77]: preferred %s, saved %s, open %s, neighbour %s, other %s\n'
        '2026-12-22 10:00:01.5 wifid[77]: machine %s uuid %s volume %s hex %s bare %s dotted %s dashed %s\n'
        '2026-12-22 10:00:01.6 wifid[77]: bssid 102030405060 on band 5G, link 80 MHz at 12:34:56\n' %
        (USER, COTTAGE, ap, MYSTERY, ANOTHER, USER, LOCAL, COMPUTER, HOME, SAVED, FREE, NEIGH, UNLISTED, SERIAL, HW_UUID, VOL_UUID,
         SERIAL.encode().hex(), ''.join(MAC), 'd45d.640a.0b0c', '-'.join(MAC)))
    w('log-daemons.txt', daemons)


STUBS = {
    'sw_vers': 'cat "$FIX/sw_vers.txt"',
    'uname': 'case "$1" in -a) cat "$FIX/uname.txt";; *) /usr/bin/uname "$@";; esac',
    'sysctl': 'case "$2" in kern.osversion) echo 25B90;; *) echo "-v mtk7927=1";; esac',   # sw_vers of the fixture says 25B78
    'ioreg': 'case "$*" in *IOPlatformExpertDevice*) cat "$FIX/ioreg-platform.txt";; *IOPCIDevice*) cat "$FIX/ioreg-pci.txt";; '
             '*"-c WTLWireless -l"*) cat "$FIX/ioreg-core.txt";; esac',
    'kextstat': 'echo "  190 0 0xffff 0x1000 0x1000 org.watchthelight.WTLWireless (0.15.5)"',
    'kmutil': 'exit 0',
    'ifconfig': 'cat "$FIX/ifconfig.txt"',
    'netstat': 'cat "$FIX/netstat.txt"',
    'networksetup': 'case "$1" in -listallhardwareports) cat "$FIX/networksetup-ports.txt";; '
                    '-listpreferredwirelessnetworks) cat "$FIX/networksetup-pref.txt";; '
                    '-listnetworkserviceorder) cat "$FIX/networksetup-order.txt";; '
                    '-getairportnetwork) echo "Current Wi-Fi Network: Home WiFi 5G";; esac',
    'mtkwifi': 'case "$1" in status) cat "$FIX/mtkwifi-status.txt";; list) cat "$FIX/mtkwifi-list.txt";; '
               'networks) cat "$FIX/mtkwifi-networks.txt";; esac',
    'system_profiler': 'cat "$FIX/airport.txt"',
    'log': 'case "$*" in *airportd*) cat "$FIX/log-daemons.txt";; *) cat "$FIX/log-kernel.txt";; esac',
    'nvram': 'echo "aapl,panic-info"',
    'last': 'echo "reboot ~ Mon Dec 22 09:00"',
    'scutil': 'case "$2" in ComputerName) echo "Jane Doe\'s MacBook Pro";; LocalHostName) echo "%s";; *) exit 1;; esac' % LOCAL,
    'hostname': 'case "$1" in -s) echo "%s";; *) echo "%s.local";; esac' % (LOCAL, LOCAL),
    'id': 'case "$1" in -un) echo "%s";; -F) echo "%s";; *) /usr/bin/id "$@";; esac' % (USER, FULL),
    'diskutil': 'cat "$FIX/diskutil.txt"',
}


def run_script(env, args=()):
    return subprocess.run(['bash', SCRIPT] + list(args), env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)


def archive_texts(path):
    """member name -> text of every file in the archive, and all member names"""
    out, names = {}, []
    with tarfile.open(path) as t:
        for m in t.getmembers():
            names.append(m.name)
            if m.isfile():
                out[m.name] = t.extractfile(m).read().decode('latin-1')
    return out, names


def main():
    if not os.path.isdir(OUT):
        os.makedirs(OUT)
    base = tempfile.mkdtemp(dir=OUT)
    fix = os.path.join(base, 'fix')
    os.mkdir(fix)
    fixtures(fix)
    stubs = os.path.join(base, 'stubs')
    os.mkdir(stubs)
    for name, body in STUBS.items():
        p = os.path.join(stubs, name)
        with open(p, 'w') as fh:
            fh.write('#!/bin/sh\n' + body + '\n')
        os.chmod(p, 0o755)

    def env_for(tag, extra_path=None):
        home = os.path.join(base, 'home-' + tag)
        tmp = os.path.join(base, 'tmp-' + tag)
        os.makedirs(os.path.join(home, 'Desktop'))
        os.makedirs(tmp)
        e = dict(os.environ)
        e.update({'HOME': home, 'TMPDIR': tmp, 'FIX': fix, 'USER': USER,
                  'PATH': (extra_path + ':' if extra_path else '') + stubs + ':' + os.environ['PATH']})
        return e, home, tmp

    # 1. the normal run
    env, home, tmp = env_for('ok')
    r = run_script(env)
    check(r.returncode == 0, 'report script exits 0')
    arcs = glob.glob(os.path.join(home, 'Desktop', 'mtk-report-*.tar.gz'))
    check(len(arcs) == 1, 'one archive on the Desktop')
    check(not os.listdir(tmp), 'no work folder left behind')
    texts, names = archive_texts(arcs[0]) if arcs else ({}, [])
    allt = '\n'.join(texts.values())
    check('REDACTED.txt' in [os.path.basename(n) for n in names], 'archive has REDACTED.txt')

    known = [HOME, CAFE, 'Caf\u00e9', LOBBY, FREE, NEIGH, JP, COTTAGE, SAVED, UNLISTED, MYSTERY, ANOTHER, USER, 'Jane', 'Doe',
             LOCAL, SERIAL, SERIAL.encode().hex(), HW_UUID, VOL_UUID, 'Caf\\u00c3\\u00a9', 'Caf?? ', 'Guest?Lobby', '?' * 18]
    known += mac_forms(MAC) + mac_forms(AP)
    # the last check: every known value, in every spelling, searched for in the finished archive (members and contents)
    blob = allt.encode('latin-1')
    low = allt.lower()
    hits = [v for v in known if v.encode('utf-8') in blob or v.lower() in low]
    check(not hits, 'archive holds none of %d known values and spellings%s' % (len(known), ' (found: %r)' % hits if hits else ''))
    for n in names:
        check(USER not in n and LOCAL not in n, 'member name %s is clean' % os.path.basename(n))

    for v in (SHA, '0x820e4000 0x0000ab12', 'rest 000102030405', 'band 5G', 'Darwin Kernel Version 25.1.0', 'xnu-12377.41.6~2',
              'ff:ff:ff:ff:ff:ff', '1:0:5e:0:0:fb', '33:33:0:0:0:fb', 'ff02::fb', 'fe80::1%lo0', '12:34:56', 'CoreWLAN: 16.0', 'PHY Mode: 802.11ac',
              '(hidden)', 'org.watchthelight.WTLWireless', '"vendor-id" = <c3140000>', 'ver 24.6.0', 'Wi-Fi', 'ProductVersion:\t\t26.1'):
        check(v in allt, 'kept as it was: %r' % v)

    def ph(pattern, text, what):
        m = re.findall(pattern, text)
        check(len(set(m)) == 1 and len(m) > 0, what + ' (%s)' % sorted(set(m)))
        return m[0] if m else None

    # equal values, equal placeholders
    mac_lines = [l for t in texts.values() for l in t.split('\n') if 'mac-' in l]
    check(len(mac_lines) > 8, 'MAC placeholders in %d lines' % len(mac_lines))
    kl = texts[next(n for n in texts if n.endswith('log-kernel.txt') or n.endswith('kernel-log.txt'))]
    dl = texts[next(n for n in texts if n.endswith('wifi-daemons.txt'))]
    ioreg = texts[next(n for n in texts if n.endswith('ioreg-WTLWireless.txt'))]
    net = texts[next(n for n in texts if n.endswith('network.txt'))]
    wl = texts[next(n for n in texts if n.endswith('mtkwifi.txt'))]
    check(re.search(r'bssid mac-\d+ on band 5G', dl) is not None, 'bssid in the daemon log replaced, also its bare spelling')
    own = re.search(r'ether (mac-\d+)', net).group(1)
    for what, where in (('dash', dl), ('bare', dl), ('dotted', dl), ('byte list', kl), ('decimal list', kl), ('ioreg colon', ioreg),
                        ('ioreg IOMACAddress', ioreg), ('ioreg local-mac-address', ioreg), ('netstat short', net)):
        check(own in where, 'own MAC has one placeholder in %s' % what)
    home_ph = re.search(r'joining (ssid-\d+) \(ch 36', kl).group(1)
    check(('"MtkTargetSsid" = "%s"' % home_ph) in ioreg and ('associated to %s (ch' % home_ph) in ioreg, 'one placeholder for the joined network in ioreg and kernel log')
    check(re.search(r'^>\* %s +36 ' % home_ph, wl, re.M) is not None, 'the same placeholder in the mtkwifi list')
    cafe_ph = re.search(r'^ \* (ssid-\d+) +6 ', wl, re.M).group(1)
    check(('"ssid":"%s"' % cafe_ph) in wl, 'old style json name and table name share a placeholder')
    check(('%s/6/-70/wpa2!' % cafe_ph) in ioreg, 'MtkScan entry cut to ASCII shares it too')
    jp_ph = re.search(r'^  +(ssid-\d+) +1 +-61 ', wl, re.M).group(1)
    check(('%s/1/-61/wpa2' % jp_ph) in ioreg, 'a name that is all question marks in MtkScan shares the placeholder of the real one')
    check(re.search(r'^\s+\(hidden\)\s+1 ', wl, re.M) is not None and '(hidden)/1/-90/open' in ioreg, 'hidden networks stay marked')
    check('band 5G' in kl and re.search(r'ssid-\d+/40/-60/wpa2', ioreg) is not None, 'a 2 character name goes where it is labelled, not out of running text')
    hdr = [l for l in wl.split('\n') if l.strip().startswith('SSID')]
    check(len(hdr) == 1 and hdr[0].split() == ['SSID', 'ch', 'rssi', 'security', 'age'], 'table header kept whole')
    sy = [t for n, t in texts.items() if n.endswith('system.txt')][0]
    check('25B78' in sy and re.search(r'^kern\.osversion:\t25B90$', sy, re.M) is not None, 'the build of the running kernel stands next to that of sw_vers')

    # 2. --no-redact keeps everything
    env, home, tmp = env_for('raw')
    r = run_script(env, ['--no-redact'])
    arcs = glob.glob(os.path.join(home, 'Desktop', 'mtk-report-*.tar.gz'))
    t2, _ = archive_texts(arcs[0]) if arcs else ({}, [])
    check(r.returncode == 0 and HOME in '\n'.join(t2.values()) and ':'.join(MAC) in '\n'.join(t2.values()), '--no-redact keeps names and MACs')

    # 3. python3 is the macOS stub (exits at once): no archive, non-zero status, nothing written
    fake = os.path.join(base, 'nopy')
    os.mkdir(fake)
    with open(os.path.join(fake, 'python3'), 'w') as fh:
        fh.write('#!/bin/sh\nexit 1\n')
    os.chmod(os.path.join(fake, 'python3'), 0o755)
    env, home, tmp = env_for('nopy', fake)
    r = run_script(env)
    check(r.returncode != 0, 'python3 missing: exit status is not 0')
    check(not glob.glob(os.path.join(home, 'Desktop', '*')), 'python3 missing: no archive')
    check(not os.listdir(tmp), 'python3 missing: nothing left in the temp folder')
    check(b'python3' in r.stdout, 'python3 missing: the script says so')

    # 4. the redaction itself fails: no archive, raw files removed
    fake = os.path.join(base, 'brokenpy')
    os.mkdir(fake)
    real = shutil.which('python3')
    with open(os.path.join(fake, 'python3'), 'w') as fh:
        fh.write('#!/bin/sh\ncase "$*" in *mtk-redact.py*) echo boom >&2; exit 1;; esac\nexec %s "$@"\n' % real)
    os.chmod(os.path.join(fake, 'python3'), 0o755)
    env, home, tmp = env_for('broken', fake)
    r = run_script(env)
    check(r.returncode != 0, 'redaction fails: exit status is not 0')
    check(not glob.glob(os.path.join(home, 'Desktop', '*')), 'redaction fails: no archive')
    check(not os.listdir(tmp), 'redaction fails: raw files removed')

    # 5. the redactor alone: refuses anything but .txt, leaves nothing on failure, a quiet input stays as it is
    raw = os.path.join(base, 'raw5')
    os.mkdir(raw)
    with open(os.path.join(raw, 'a.bin'), 'w') as fh:
        fh.write('x')
    facts = os.path.join(base, 'facts.json')
    with open(facts, 'w') as fh:
        fh.write('{"user": "nobody1", "ssids": ["Known Name"]}')
    r = subprocess.run([sys.executable, '-I', REDACT, '--facts', facts, raw, os.path.join(base, 'out5')], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE)
    check(r.returncode == 2 and not os.path.exists(os.path.join(base, 'out5')), 'redactor refuses a file that is not .txt')
    os.remove(os.path.join(raw, 'a.bin'))
    quiet = 'W 0x820e4000 0x0000ab12\nsha256 %s\nkernel 24.6.0 ch 36 rssi -50\nff:ff:ff:ff:ff:ff 00:00:00:00:00:00\n' % SHA
    with open(os.path.join(raw, 'a.txt'), 'w') as fh:
        fh.write(quiet)
    r = subprocess.run([sys.executable, '-I', REDACT, '--facts', facts, raw, os.path.join(base, 'out5')], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE)
    with open(os.path.join(base, 'out5', 'a.txt')) as fh:
        got = fh.read()
    check(r.returncode == 0 and got == quiet, 'a text with nothing to hide comes out unchanged')

    r = subprocess.run([sys.executable, '-I', '-W', 'error', '-c', 'import sys; compile(open(sys.argv[1], "rb").read(), sys.argv[1], "exec")', REDACT],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    check(r.returncode == 0, 'the redactor compiles without a SyntaxWarning (Python 3.12 and newer)')

    # 6. a short user name goes everywhere as a whole word; longer words that contain it, and common names, stay
    raw6 = os.path.join(base, 'raw6')
    os.mkdir(raw6)
    facts6 = os.path.join(base, 'facts6.json')
    with open(facts6, 'w') as fh:
        fh.write('{"user": "zed"}')
    with open(os.path.join(raw6, 'a.txt'), 'w') as fh:
        fh.write('user zed at /Users/zed/x hello zed, Zed.\nzedx zeds azed stay\n')
    r = subprocess.run([sys.executable, '-I', REDACT, '--facts', facts6, raw6, os.path.join(base, 'out6')], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE)
    with open(os.path.join(base, 'out6', 'a.txt')) as fh:
        got = fh.read()
    check(r.returncode == 0 and re.search(r'(?i)(?<![a-z0-9])zed(?![a-z0-9])', got) is None, 'short user name replaced as a whole word')
    check('zedx zeds azed stay' in got, 'words that only contain the short user name stay')
    with open(facts6, 'w') as fh:
        fh.write('{"user": "admin"}')
    with open(os.path.join(raw6, 'a.txt'), 'w') as fh:
        fh.write('admin and root stay\n')
    r = subprocess.run([sys.executable, '-I', REDACT, '--facts', facts6, raw6, os.path.join(base, 'out6b')], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE)
    with open(os.path.join(base, 'out6b', 'a.txt')) as fh:
        got = fh.read()
    check(r.returncode == 0 and got == 'admin and root stay\n', 'a common user name is not turned into a placeholder')

    print('%d checks failed' % len(fails) if fails else 'report tests: all checks passed')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
