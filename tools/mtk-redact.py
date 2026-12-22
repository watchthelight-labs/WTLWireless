#!/usr/bin/env python3
# <wtl> project: wtlwireless | file: tools/mtk-redact.py | author: watchthelight </wtl>
"""Replace what identifies a person or a network in the text files of a bug report.

  python3 tools/mtk-redact.py [--facts FILE] RAW_DIR OUT_DIR

mtk-report.sh collects into RAW_DIR, runs this, and packs OUT_DIR. OUT_DIR must not exist; it is only created after every
file was redacted and checked, so a failure leaves nothing behind (exit status not 0). Files other than *.txt are refused.

What is replaced, with the same placeholder for the same value everywhere:
  MAC addresses     colon, dash, dotted and bare spellings, <12 hex> and "12 hex" in properties named mac, addr, bssid or ether,
                    byte lists (0xaa, 0xbb ...) next to such a name, and every spelling of a MAC seen anywhere else   mac-N
  network names     rows of `mtkwifi list`, "ssid" in `mtkwifi ... --json`, the MtkTargetSsid, MtkScan, MtkState and
                    MtkAutoOpenSsids properties, the sections of the Wi-Fi system profile, ssid labels in logs, and the
                    names the machine knows (preferred and saved networks); then every other place the name occurs   ssid-N
  host and user     user name, full name, computer, local host and host name, /Users/<name>, <name>.local                 host-N, user-N
  serial and UUIDs  serial number, hardware UUID, volume UUIDs (and the serial as hex in ioreg data)                    serial-N, uuid-N
  IPv6 addresses    they carry the provider prefix and, for EUI-64 ones, the MAC (not ::1, fe80::1 or multicast)         ip6-N
Not replaced, so that logs stay useful: firmware hashes, register dumps, version strings, broadcast and multicast MACs,
and words that are common (open, wpa2, ...). A network or host name of fewer than 4 characters is replaced where it is labelled (table row,
property, section, ssid label), not in running text; a user name of 3 or more characters goes everywhere as a whole word.
Twelve hex digits in a property that is not named mac, addr, bssid or ether stay unless the same MAC shows up in another
spelling (they are most often hashes).

Everything is matched as bytes read as Latin-1 (one character per byte), so UTF-8 names and the \\u00XX escapes of older
mtkwifi versions agree. Python 3.9 is enough (macOS ships it).
"""
import json
import os
import plistlib
import re
import subprocess
import sys

PLACEHOLDER = re.compile(r'^(ssid|mac|host|user|serial|uuid|ip6)-\d+$')
COMMON = {'open', 'wpa2', 'wpa3', 'none', 'null', 'true', 'false', 'wifi', 'wi-fi', 'airport', 'apple', 'default',
          'network', 'hidden', 'unknown', 'scan', 'join', 'idle', 'root', 'admin', 'user', 'users', 'guest', 'wheel',
          'local', 'localhost', 'mac', 'macbook', 'macbook-pro', 'macbook-air', 'imac', 'mac-mini', 'macmini',
          'mac-studio', 'mac-pro', 'darwin', 'ethernet', 'thunderbolt', 'bluetooth', 'loopback'}
SKIP_NAMES = {'', '(hidden)', '(no networks)', '(null)', '<redacted>', '<private>', 'none', 'nil', 'null', '(redacted)'}
CURLY = '\u2019'.encode('utf-8').decode('latin-1')


def lat(s):
    """A str as the one-character-per-byte text everything below matches against."""
    return s.encode('utf-8', 'surrogateescape').decode('latin-1')


class Table(object):
    """value -> number; every spelling of one value shares the number."""

    def __init__(self, fmt):
        self.fmt = fmt
        self.num = {}
        self.n = 0

    def ph(self, value, variants=()):
        keys = [value] + [v for v in variants if v != value]
        n = None
        for k in keys:
            if k in self.num:
                n = self.num[k]
                break
        if n is None:
            self.n += 1
            n = self.n
        for k in keys:
            self.num.setdefault(k, n)
        return self.fmt % n


def is_name(v):
    return v.strip() not in SKIP_NAMES and not PLACEHOLDER.match(v.strip())


def json_new(s):
    out = []
    for ch in s:
        if ch == '"' or ch == '\\':
            out.append('\\' + ch)
        elif ord(ch) < 0x20:
            out.append('\\u%04x' % ord(ch))
        else:
            out.append(ch)
    return ''.join(out)


def json_old(s):
    return ''.join('\\u%04x' % ord(ch) if ord(ch) > 0x7e else json_new(ch) for ch in s)


def ssid_variants(name):
    """The ways one network name shows up: as is, JSON escaped (old and new mtkwifi), cut to ASCII by mtkwifi list and
    by the MtkScan property, and without trailing blanks (the list pads the name)."""
    masked = ''.join(c if 0x20 <= ord(c) <= 0x7e else '?' for c in name)
    scan = masked.replace(';', '?').replace('/', '?')
    out = []
    for v in (name, name.rstrip(), json_new(name), json_old(name), masked, scan):
        if v and v not in out:
            out.append(v)
    return out


def host_variants(name):
    n = name.lower().strip()
    out = [n]
    base = n.split('.')[0] if '.' in n else n
    for v in (base, n.replace(' ', '-'), n.replace("'", '').replace(' ', '-'), n.replace(CURLY, '').replace(' ', '-'),
              n.replace("'", CURLY), n.replace(' ', '_')):
        if v and v not in out:
            out.append(v)
    return out


def global_ok(v, minlen=4):
    """May this value be replaced in running text (not only where it is labelled)?"""
    s = v.strip()
    if len(s) < minlen or sum(1 for c in s if c != '?') < 3:
        return False
    return s.lower() not in COMMON and not PLACEHOLDER.match(s)


def edge_re(v):
    """regex of v that does not match inside a longer word"""
    pre = '(?<![A-Za-z0-9])' if v[:1].isalnum() and ord(v[0]) < 128 else ''
    post = '(?![A-Za-z0-9])' if v[-1:].isalnum() and ord(v[-1]) < 128 else ''
    return pre + re.escape(v) + post


def find_word(text, v, ci=False):
    """independent of the regexes above: does v occur in text as a whole word?"""
    t, w = (text.lower(), v.lower()) if ci else (text, v)
    i = t.find(w)
    while i >= 0:
        a = t[i - 1] if i else ''
        b = t[i + len(w)] if i + len(w) < len(t) else ''
        okl = not (w[0].isalnum() and ord(w[0]) < 128 and a.isalnum() and ord(a) < 128)
        okr = not (w[-1].isalnum() and ord(w[-1]) < 128 and b.isalnum() and ord(b) < 128)
        if okl and okr:
            return True
        i = t.find(w, i + 1)
    return False


HEX = '[0-9A-Fa-f]'
MAC_COLON = re.compile(r'\b(' + HEX + '{2}(?::' + HEX + '{2}){5})\b')
MAC_COLON_SHORT = re.compile(r'(?<![\w:.-])((?:' + HEX + '{1,2}:){5}' + HEX + '{1,2})' + r'(?![\w:])')
MAC_DASH = re.compile(r'(?<![0-9A-Za-z-])(' + HEX + '{2}(?:-' + HEX + '{2}){5})(?![0-9A-Za-z-])')
MAC_BYTES = re.compile(r'(?<!' + HEX + r')((?:0[xX])?' + HEX + r'{2}(?:[ ,]{1,2}(?:0[xX])?' + HEX + r'{2}){5})(?!' + HEX + ')')
MAC_BARE = re.compile('(?<!' + HEX + ')(' + HEX + '{12})(?!' + HEX + ')')
MAC_DOTTED = re.compile('(?<![0-9A-Za-z.])(' + HEX + '{4}\\.' + HEX + '{4}\\.' + HEX + '{4})(?![0-9A-Za-z.])')
MAC_DEC = re.compile(r'(?<![\d.])(\d{1,3}(?:[ ,]{1,2}\d{1,3}){5})(?![\d.])')
MAC_LABEL = re.compile(r'(?i)(mac|addr|bssid|ether)')
MAC_PROP = re.compile(r'^(.*"[^"]*(?i:mac|addr|bssid|ether)[^"]*"\s*=)(.*)$')
IP6 = re.compile(r'(?<![\w:])((?:' + HEX + '{0,4}:){2,7}' + HEX + '{0,4})' + r'(?![\w:])')
HOST_LOCAL = re.compile(r'(?<![\w.-])([A-Za-z0-9][A-Za-z0-9-]{1,62})\.local\b')
USER_PATH = re.compile(r'(/Users/)([^/\s"\'<>:\\]+)')
UNAME = re.compile(r'^(Darwin\s+)(\S+)(\s+\d+\.\d+)')

JSON_SSID = re.compile(r'("ssid"\s*:\s*)("(?:[^"\\]|\\.)*")')
PROP_SSID = re.compile(r'^(.*"Mtk(?:Target|Want)?Ssid"\s*=\s*")(.*)("\s*)$')
PROP_SCAN = re.compile(r'^(.*"MtkScan"\s*=\s*")(.*)("\s*)$')
SCAN_ENTRY = re.compile(r'^(.*)(/\d+/-?\d+/(?:open|wep|wpa|wpa2)!?)$')
PROP_AUTO = re.compile(r'^(.*"MtkAutoOpenSsids"\s*=\s*\()(.*)(\)\s*)$')
JOIN_TEXT = re.compile(r'(\bW5 joining |\bW5 pass: associated to )(.+?)( \(ch \d+, )')
STATUS_NET = re.compile(r'^(network:\s+)(.+?)(\s+ch \d+\s+rssi )')
LABEL_Q = re.compile(r'(?i)(\bssid["\']?\s*[=:]\s*|\bssid\s+)"((?:[^"\\]|\\.)*)"')
LABEL_Q1 = re.compile(r"(?i)(\bssid[\"']?\s*[=:]\s*)'([^']*)'")
LABEL_U = re.compile(r'(?i)(\bssid["\']?\s*[=:]\s*)([^\s"\',;<>()\[\]]+)')
LABEL_LINE = re.compile(r'(?i)^(\s*(?:ssid|network name|current wi-fi network)\s*:\s*)(\S.*?)(\s*)$')
SECTION = re.compile(r'^(\s*)(Current Network Information|Other Local Wi-Fi Networks|Preferred Networks|Known Networks|'
                     r'Saved Networks|Other Networks)\s*:\s*$')
TABLE_HEAD = re.compile(r'^\s{3}SSID\s+ch\s+rssi\s+security\s+age\s*$')
TABLE_TAIL = re.compile(r'^ +\d{1,3} +-?\d+ {2}\S.*\d+s$')
TABLE_ROW = re.compile(r'^([ >*]{2} )(.+?)(\s+\d{1,3}\s+-?\d+\s{2}\S.*\d+s\s*)$')
SERIAL_LABEL = re.compile(r'(?i)^(.*(?:"IOPlatformSerialNumber"\s*=\s*"|serial number(?: \(system\))?\s*:\s*))([A-Za-z0-9]{6,20})(.*)$')
UUID_LABEL = re.compile(r'(?i)^(.*(?:"IOPlatformUUID"\s*=\s*"|hardware uuid\s*:\s*|provisioning udid\s*:\s*|volume uuid\s*:\s*))'
                        r'([0-9A-Fa-f-]{16,40})(.*)$')
SERIAL_DATA = re.compile(r'^(.*"serial-number"\s*=\s*<)(' + HEX + r'+)(>.*)$')


def canon_mac(s):
    """12 lower case hex digits for any spelling of six bytes (colon, dash, dotted, bare, 0x lists), else None"""
    parts = [re.sub('^0[xX]', '', p) for p in re.split(r'[:.\- ,]+', s.strip())]
    if len(parts) == 6 and all(1 <= len(p) <= 2 for p in parts):
        h = ''.join(p.zfill(2) for p in parts)
    elif len(parts) == 3 and all(len(p) == 4 for p in parts):
        h = ''.join(parts)
    elif len(parts) == 1 and len(parts[0]) == 12:
        h = parts[0]
    else:
        return None
    return h.lower() if re.match('^' + HEX + '{12}$', h) else None


def keep_mac(c):
    return c in ('ffffffffffff', '000000000000') or c.startswith('01005e') or c.startswith('3333')


class Redactor(object):
    def __init__(self, facts):
        self.macs = Table('mac-%02d')
        self.ssids = Table('ssid-%d')
        self.hosts = Table('host-%d')
        self.users = Table('user-%d')
        self.serials = Table('serial-%d')
        self.uuids = Table('uuid-%d')
        self.ip6s = Table('ip6-%d')
        self.in_table = False
        self.sec_indent = None
        self.child_indent = None
        self.acct = facts.get('user', '')
        self.acct_res = []
        for k in facts.get('macs', []):
            c = canon_mac(k)
            if c and not keep_mac(c):
                self.macs.ph(c)
        for n in facts.get('ssids', []):
            self.add_ssid(n)
        for n in facts.get('hosts', []):
            self.add_host(n)
        for n in [facts.get('user', ''), facts.get('fullname', '')]:
            if n and len(n) >= 3:
                self.add_user(n)
        acct = facts.get('user', '')
        if acct:
            self.acct_res = [re.compile(r'(/Users/)' + re.escape(acct) + r'\b'),
                             re.compile(r'(\buser\w*[:=\s]+)' + re.escape(acct) + r'\b', re.I)]
        for n in facts.get('serials', []):
            if len(n) >= 6:
                self.add_serial(n)
        for n in facts.get('uuids', []):
            if len(n) >= 16:
                self.uuids.ph(n.lower())

    # ---- placeholders
    def add_ssid(self, n):
        return self.ssids.ph(n, ssid_variants(n)) if is_name(n) else n

    def add_host(self, n):
        n = n.strip()
        if len(n) < 2 or n.lower() in COMMON:
            return n
        return self.hosts.ph(n.lower(), host_variants(n))

    def add_user(self, n):
        return self.users.ph(n.lower()) if n.lower() not in COMMON else n

    def add_serial(self, n):
        return self.serials.ph(n.upper())

    def mac(self, c):
        return self.macs.ph(c)

    # ---- sweep 1: structure, labels, discovery
    def sub_mac_colon(self, m):
        c = canon_mac(m.group(1))
        if not c or keep_mac(c):
            return m.group(0)
        return self.mac(c)

    def sub_ip6(self, m):
        v = m.group(1)
        if not ('::' in v or v.count(':') == 7) or v.lower() in ('::1', 'fe80::1', 'fe80::', '::') or v.lower().startswith('ff'):
            return v
        return self.ip6s.ph(v.lower())

    def name_sub(self, m, gi=2):
        v = m.group(gi)
        if not is_name(v):
            return m.group(0)
        a, b = m.start(gi) - m.start(0), m.end(gi) - m.start(0)
        s = m.group(0)
        return s[:a] + self.add_ssid(v) + s[b:]

    def sub_json_ssid(self, m):
        tok = m.group(2)
        try:
            v = json.loads(tok)
        except ValueError:
            v = tok[1:-1]
        if not is_name(v):
            return m.group(0)
        return m.group(1) + '"' + self.add_ssid(v) + '"'

    def struct_line(self, line):
        # the Wi-Fi system profile: names are section headers
        sm = SECTION.match(line)
        if sm:
            self.sec_indent, self.child_indent = len(sm.group(1)), None
            return line
        if self.sec_indent is not None and line.strip():
            ind = len(line) - len(line.lstrip(' '))
            if ind <= self.sec_indent:
                self.sec_indent = None
            else:
                if self.child_indent is None:
                    self.child_indent = ind
                if ind == self.child_indent and line.rstrip().endswith(':'):
                    v = line.strip()[:-1]
                    if is_name(v):
                        return line[:ind] + self.add_ssid(v) + ':'
                return line
        # mtkwifi list: a table with the name in a padded column
        if TABLE_HEAD.match(line):
            self.in_table = True
            return line
        if self.in_table:
            if not line.strip() or line.startswith('* = '):
                self.in_table = False
            else:
                row = line.rstrip('\r')
                if len(row) > 36 and row[2] == ' ' and row[35] == ' ' and TABLE_TAIL.match(row[35:].rstrip()):
                    v = row[3:35].rstrip()
                    if is_name(v):
                        ph = self.add_ssid(v)
                        return row[:3] + ph + ' ' * max(0, 32 - len(ph)) + line[35:]
                    return line
                tm = TABLE_ROW.match(row)
                if tm and is_name(tm.group(2)):
                    return tm.group(1) + self.add_ssid(tm.group(2)) + tm.group(3) + line[len(row):]
        out = line
        if '"ssid"' in out:
            out = JSON_SSID.sub(self.sub_json_ssid, out)
        m = PROP_SSID.match(out)
        if m and is_name(m.group(2)):
            out = m.group(1) + self.add_ssid(m.group(2)) + m.group(3)
        m = PROP_SCAN.match(out)
        if m:
            ents = []
            for e in m.group(2).split('; '):
                em = SCAN_ENTRY.match(e)
                ents.append(self.add_ssid(em.group(1)) + em.group(2) if em and is_name(em.group(1)) else e)
            out = m.group(1) + '; '.join(ents) + m.group(3)
        m = PROP_AUTO.match(out)
        if m:
            body = m.group(2)
            if body.startswith('"') and body.endswith('"'):
                names = body[1:-1].split('","')
                out = m.group(1) + '"' + '","'.join(self.add_ssid(n) if is_name(n) else n for n in names) + '"' + m.group(3)
        out = JOIN_TEXT.sub(self.name_sub, out)
        m = STATUS_NET.match(out)
        if m:
            out = self.name_sub(m)
        for rx in (LABEL_Q, LABEL_Q1, LABEL_U):
            if re.search(r'(?i)ssid', out):
                out = rx.sub(self.name_sub, out)
        m = LABEL_LINE.match(out)
        if m and is_name(m.group(2)):
            out = m.group(1) + self.add_ssid(m.group(2)) + m.group(3)
        # people and machines
        out = HOST_LOCAL.sub(lambda m: self.add_host(m.group(1)) + '.local' if m.group(1).lower() not in COMMON else m.group(0), out)
        m = UNAME.match(out)
        if m:
            out = m.group(1) + (self.add_host(m.group(2)) if '.' not in m.group(2) else m.group(2)) + m.group(3) + out[m.end():]
        out = USER_PATH.sub(lambda m: m.group(1) + (self.add_user(m.group(2)) if m.group(2) not in ('Shared', 'Guest', 'Library', 'Deleted') else m.group(2)), out)
        for rx in self.acct_res:
            out = rx.sub(lambda m: m.group(1) + self.users.ph(self.acct.lower()), out)
        m = SERIAL_LABEL.match(out)
        if m:
            out = m.group(1) + self.add_serial(m.group(2)) + m.group(3)
        m = UUID_LABEL.match(out)
        if m:
            out = m.group(1) + self.uuids.ph(m.group(2).lower()) + m.group(3)
        m = SERIAL_DATA.match(out)
        if m:
            try:
                raw = bytes.fromhex(m.group(2)).split(b'\0')[0].decode('latin-1')
            except ValueError:
                raw = ''
            if len(raw) >= 6 and raw.isalnum():
                self.add_serial(raw)
                out = m.group(1) + self.serials.ph(raw.upper()) + m.group(3)
        # MAC addresses
        out = MAC_COLON.sub(self.sub_mac_colon, out)
        out = MAC_DASH.sub(self.sub_mac_colon, out)
        out = IP6.sub(self.sub_ip6, out)
        out = MAC_COLON_SHORT.sub(self.sub_mac_colon, out)
        m = MAC_PROP.match(out)
        if m:
            out = m.group(1) + MAC_BARE.sub(self.sub_mac_bare_always, m.group(2))
        if MAC_LABEL.search(out):
            out = MAC_BYTES.sub(self.sub_mac_bytes_always, out)
        return out

    def sub_mac_bare_always(self, m):
        c = m.group(1).lower()
        return m.group(0) if keep_mac(c) else self.mac(c)

    def sub_mac_bytes_always(self, m):
        c = ''.join(re.findall(r'(?:0[xX])?(' + HEX + '{2})', m.group(1))).lower()
        return m.group(0) if len(c) != 12 or keep_mac(c) else self.mac(c)

    # ---- sweep 2: every place a known value occurs
    def build_global(self):
        rx = []
        names = set(k for k in self.ssids.num if global_ok(k))
        self.g_ssid = None
        if names:
            self.g_ssid = re.compile('|'.join(edge_re(v) for v in sorted(names, key=len, reverse=True)))
        hosts = set(k for k in self.hosts.num if global_ok(k))
        self.g_host = None
        if hosts:
            self.g_host = re.compile('|'.join(edge_re(v) for v in sorted(hosts, key=len, reverse=True)), re.I)
        users = set(k for k in self.users.num if global_ok(k, 3))
        self.g_user = None
        if users:
            self.g_user = re.compile('|'.join(edge_re(v) for v in sorted(users, key=len, reverse=True)), re.I)
        ids = {}
        for k in self.serials.num:
            ids[k.lower()] = ('serial', k)
            ids[k.encode('latin-1', 'replace').hex()] = ('serial', k)
        for k in self.uuids.num:
            ids[k.lower()] = ('uuid', k)
        self.ids = ids
        self.g_id = re.compile('|'.join(re.escape(v) for v in sorted(ids, key=len, reverse=True)), re.I) if ids else None

    def known_mac(self, c):
        return c in self.macs.num

    def sub_known(self, m):
        c = canon_mac(m.group(1))
        return self.mac(c) if c and self.known_mac(c) else m.group(0)

    def sub_known_bytes(self, m):
        c = ''.join(re.findall(r'(?:0[xX])?(' + HEX + '{2})', m.group(1))).lower()
        return self.mac(c) if len(c) == 12 and self.known_mac(c) else m.group(0)

    @staticmethod
    def dec_mac(s):
        v = [int(x) for x in re.split(r'[ ,]+', s)]
        return None if max(v) > 255 else ''.join('%02x' % x for x in v)

    def sub_known_dec(self, m):
        c = self.dec_mac(m.group(1))
        return self.mac(c) if c and self.known_mac(c) else m.group(0)

    def sub_id(self, m):
        kind, k = self.ids[m.group(0).lower()]
        return (self.serials if kind == 'serial' else self.uuids).ph(k)

    def global_line(self, text):
        if self.g_ssid:
            text = self.g_ssid.sub(lambda m: self.ssids.ph(m.group(0)), text)
        if self.g_host:
            text = self.g_host.sub(lambda m: self.hosts.ph(m.group(0).lower()), text)
        if self.g_user:
            text = self.g_user.sub(lambda m: self.users.ph(m.group(0).lower()), text)
        if self.g_id:
            text = self.g_id.sub(self.sub_id, text)
        if self.macs.num:
            text = MAC_BYTES.sub(self.sub_known_bytes, text)
            text = MAC_BARE.sub(self.sub_known, text)
            text = MAC_DOTTED.sub(self.sub_known, text)
            text = MAC_DEC.sub(self.sub_known_dec, text)
        return text

    # ---- last check, written without the regexes above
    def leftovers(self, text):
        bad = []
        for k in self.ssids.num:
            if global_ok(k) and find_word(text, k):
                bad.append('network name')
        for k in self.hosts.num:
            if global_ok(k) and find_word(text, k, True):
                bad.append('host name')
        for k in self.users.num:
            if global_ok(k, 3) and find_word(text, k, True):
                bad.append('user name')
        low = text.lower()
        for k in self.ids:
            if k in low:
                bad.append('serial or UUID')
        # a MAC address that is still there, in any of its spellings
        for rx in (MAC_COLON_SHORT, MAC_COLON, MAC_DASH, MAC_BYTES, MAC_BARE, MAC_DOTTED, MAC_DEC):
            for m in rx.finditer(text):
                c = canon_mac(m.group(1)) if rx is not MAC_DEC else self.dec_mac(m.group(1))
                if c and c in self.macs.num:
                    bad.append('MAC address')
        return bad


def run(*cmd):
    try:
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=15)
    except Exception:
        return ''
    return r.stdout.decode('latin-1') if r.returncode == 0 else ''


def gather_facts():
    """What this machine knows about itself and its networks (everything is best effort)."""
    f = {'hosts': [], 'serials': [], 'uuids': [], 'ssids': [], 'macs': []}
    f['user'] = os.environ.get('USER') or run('id', '-un').strip()
    f['fullname'] = run('id', '-F').strip()
    for c in (('scutil', '--get', 'ComputerName'), ('scutil', '--get', 'LocalHostName'), ('scutil', '--get', 'HostName'),
              ('hostname',), ('hostname', '-s'), ('uname', '-n')):
        v = run(*c).strip()
        if v:
            f['hosts'].append(v)
    for line in run('ioreg', '-rd1', '-c', 'IOPlatformExpertDevice').splitlines():
        m = re.search(r'"IOPlatformSerialNumber"\s*=\s*"([^"]+)"', line)
        if m:
            f['serials'].append(m.group(1))
        m = re.search(r'"IOPlatformUUID"\s*=\s*"([^"]+)"', line)
        if m:
            f['uuids'].append(m.group(1))
    for vol in ('/', '/System/Volumes/Data'):
        try:
            d = plistlib.loads(run('diskutil', 'info', '-plist', vol).encode('latin-1'))
        except Exception:
            continue
        for k in ('VolumeUUID', 'DiskUUID'):
            if isinstance(d.get(k), str):
                f['uuids'].append(d[k])
    ports = run('networksetup', '-listallhardwareports')
    for dev in re.findall(r'Hardware Port: (?:Wi-Fi|AirPort)\s*\nDevice: (\w+)', ports):
        for line in run('networksetup', '-listpreferredwirelessnetworks', dev).splitlines()[1:]:
            if line[:1] in ('\t', ' ') and line.strip():
                f['ssids'].append(line.strip())
        m = re.match(r'Current Wi-Fi Network: (.+)', run('networksetup', '-getairportnetwork', dev).strip())
        if m:
            f['ssids'].append(m.group(1))
    for line in run('mtkwifi', 'networks').splitlines():
        m = re.match(r'^\d+\. (.+) \((?:open|wpa2-psk)\)$', line)
        if m:
            f['ssids'].append(m.group(1))
    return f


def load_facts(path):
    with open(path, encoding='utf-8') as fh:
        d = json.load(fh)
    out = {}
    for k, v in d.items():
        out[k] = [lat(x) for x in v] if isinstance(v, list) else lat(v)
    return out


def main(argv):
    facts = None
    args = []
    i = 1
    while i < len(argv):
        if argv[i] == '--facts' and i + 1 < len(argv):
            facts = load_facts(argv[i + 1])
            i += 1
        else:
            args.append(argv[i])
        i += 1
    if len(args) != 2:
        sys.stderr.write(__doc__.split('\n\n')[0] + '\n')
        return 2
    raw, out = args
    if os.path.exists(out):
        sys.stderr.write('mtk-redact: %s exists\n' % out)
        return 2
    names = sorted(os.listdir(raw))
    for n in names:
        if not n.endswith('.txt') or not os.path.isfile(os.path.join(raw, n)):
            sys.stderr.write('mtk-redact: refusing %s (only .txt files)\n' % n)
            return 2
    r = Redactor(facts if facts is not None else gather_facts())
    texts = {}
    for n in names:
        with open(os.path.join(raw, n), 'rb') as fh:
            data = fh.read().decode('latin-1')
        r.in_table, r.sec_indent, r.child_indent = False, None, None
        parts = data.split('\n')
        texts[n] = [r.struct_line(p) for p in parts]
    r.build_global()
    done = {}
    for n in names:
        done[n] = '\n'.join(r.global_line(p) for p in texts[n])
    bad = {}
    for n in names:
        for what in r.leftovers(done[n]):
            bad.setdefault(n, set()).add(what)
    if bad:
        for n in sorted(bad):
            sys.stderr.write('mtk-redact: %s still holds a %s\n' % (n, ', a '.join(sorted(bad[n]))))
        return 3
    os.makedirs(out)
    for n in names:
        with open(os.path.join(out, n), 'wb') as fh:
            fh.write(done[n].encode('latin-1'))
    with open(os.path.join(out, 'REDACTED.txt'), 'w') as fh:
        fh.write('%d MAC addresses, %d IPv6 addresses, %d host names, %d user names, %d serial numbers, %d UUIDs and %d network names '
                 'replaced by placeholders (same placeholder for the same value throughout).\n' %
                 (r.macs.n, r.ip6s.n, r.hosts.n, r.users.n, r.serials.n, r.uuids.n, r.ssids.n))
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main(sys.argv))
    except SystemExit:
        raise
    except Exception as e:
        sys.stderr.write('mtk-redact: failed (%s)\n' % type(e).__name__)
        sys.exit(1)
