#!/usr/bin/env python3
# <wtl> project: wtlwireless | file: tests/native/native_static_test.py | author: watchthelight </wtl>
# SPDX-License-Identifier: ISC
# Static checks of the native front end. The kext cannot be linked or run on the host, so these read the sources:
#   1. every override that abi/<build>/iface_stubs.inc declares has exactly one definition for that build (generated stub or
#      hand-written), counting the #if MTK_ABI_SEQUOIA blocks the way the compiler does (genhdr.py does not).
#   2. the candidate list bytes of the association request are only read when candidates are switched on;
#   3. setWCL_ASSOCIATE clears the join state before it starts the core's join, so a fast result is not lost;
#      serviceJoin takes result and address from the core only when the core has answered this join.
# Each check also runs on a small good and a small bad sample, to show that it stays quiet on correct code.
import os, re, sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
fails = 0

def check(name, ok, detail=''):
    global fails
    print('%s %s%s' % ('ok  ' if ok else 'FAIL', name, (': ' + detail) if detail and not ok else ''))
    if not ok:
        fails += 1

def preprocess(text, sequoia):
    """Keep the lines the compiler would see: #if [!]defined(MTK_ABI_SEQUOIA) / #else / #endif, nested."""
    out, stack = [], []   # stack of (this branch is live, the parent is live)
    for line in text.split('\n'):
        s = line.strip()
        m = re.match(r'#\s*if\s+(!?)\s*defined\(MTK_ABI_SEQUOIA\)', s)
        parent = all(a for a, _ in stack)
        if m:
            live = sequoia != bool(m.group(1))
            stack.append((live, parent))
            continue
        if re.match(r'#\s*else\b', s) and stack:
            live, p = stack[-1]
            stack[-1] = (not live, p)
            continue
        if re.match(r'#\s*endif\b', s) and stack:
            stack.pop()
            continue
        if all(a for a, _ in stack):
            out.append(line)
    return '\n'.join(out)

def declared_and_generated(inc):
    decls = re.search(r'#ifdef MTK_IFACE_DECLS\n(.*?)\n#endif', inc, re.S).group(1)
    defs = re.search(r'#ifdef MTK_IFACE_DEFS\n(.*?)\n#endif', inc, re.S).group(1)
    names = re.findall(r'^\s+[\w:<>*& ]+?\b(\w+)\(.*\)\s*override;', decls, re.M)
    gen = re.findall(r'WTLWirelessNativeIf::(\w+)\(', defs)
    return names, gen

def hand_written(sources, sequoia):
    got = []
    for t in sources:
        got += re.findall(r'^(?:[\w:<>*&]+[ \t]+)+WTLWirelessNativeIf::(\w+)\(', preprocess(t, sequoia), re.M)
    return got

def undefined_overrides(inc, sources, sequoia):
    names, gen = declared_and_generated(inc)
    have = gen + hand_written(sources, sequoia)
    return [n for n in names if have.count(n) != 1]

def candidate_reads_unguarded(src):
    """Statements that read the candidate list bytes b[0x22x] without 'useCandidate' in the same statement."""
    bad = []
    for m in re.finditer(r'\bb\[0x2[0-9a-f]{2}\]', src):
        start = max(src.rfind(';', 0, m.start()), src.rfind('}', 0, m.start()), src.rfind('{', 0, m.start()))
        end = src.find(';', m.end())
        if 'useCandidate' not in src[start + 1:end]:
            bad.append(src[start + 1:end].strip()[:60])
    return bad

def join_state_after_core_join(src):
    """True when setWCL_ASSOCIATE resets joinDone only after it started the core join."""
    body = src[src.index('::setWCL_ASSOCIATE('):]
    body = body[:body.index('\n}\n')]
    run = body.find('runAction(gatedJoin')
    reset = body.find('joinDone = false')
    return run >= 0 and (reset < 0 or reset > run)


def join_state_lost_on_refusal(src):
    """True when setWCL_ASSOCIATE clears the join state before the core join but does not put the old state back
    when the core refuses the join (rc != 0), which would drop the result of a join that is still active."""
    body = src[src.index('::setWCL_ASSOCIATE('):]
    body = body[:body.index('\n}\n')]
    refuse = body.find('if (rc != 0)')
    if refuse < 0:
        return True
    tail = body[refuse:body.find('\n', refuse)]
    return not ('joinDone = ' in tail and 'joinPolls = ' in tail)


def old_answer_after_timeout(src):
    """True when serviceJoin takes joinResult or joinBssid without asking whether the core has answered: after a join that
    timed out they still hold the answer to an earlier one."""
    body = src[src.index('::serviceJoin('):]
    body = body[:body.index('\n}\n')]
    uses = [l for l in body.split('\n') if re.search(r'\bjoinResult\b|\bjoinBssid\b', l)]
    return not uses or any(not re.search(r'\bdone \?|if \(done\)', l) for l in uses)

def rssi_flag_on_unknown(src):
    """True when buildBeacon sets the rssi-valid flag from 'rssi != 0' and not from 'rssi != -127' (the core's unknown)."""
    body = src[src.index('void buildBeacon('):]
    body = body[:body.index('\n}\n')]
    return '0x4000u' in body and '(b.rssi != -127 ? 0x4000u' not in body

def unbind_without_lock_guard(src):
    """free() runs unbindCore() after an init() whose IOLockAlloc failed: the lock may be missing"""
    body = re.search(r'::unbindCore\(\) \{\n(.*?)\n\}', src, re.S).group(1)
    return not re.search(r'if \(!lock\) return;', body.split('IOLockLock(lock)')[0])

def main():
    nat = os.path.join(ROOT, 'src', 'native')
    sources = [open(os.path.join(nat, f), encoding='utf-8').read() for f in sorted(os.listdir(nat)) if f.endswith('.cpp')]
    req = open(os.path.join(nat, 'WTLWirelessNativeReq.cpp'), encoding='utf-8').read()

    # 1. definitions
    inc_t = 'x\n#ifdef MTK_IFACE_DECLS\n    IOReturn getA(int* a1) override;\n    IOReturn getB(int* a1) override;\n#endif\n#ifdef MTK_IFACE_DEFS\nIOReturn WTLWirelessNativeIf::getA(int*) { return 0; }\n#endif\n'
    hw = '#if defined(MTK_ABI_SEQUOIA)\nIOReturn WTLWirelessNativeIf::getB(int *d) {\n    return 0;\n}\n#endif\n'
    check('sample: getB only on Sequoia is missing on Tahoe', undefined_overrides(inc_t, [hw], False) == ['getB'])
    check('sample: getB only on Sequoia is fine on Sequoia', undefined_overrides(inc_t, [hw], True) == [])
    check('sample: duplicate definition is caught', undefined_overrides(inc_t, [hw, hw.replace('#if defined', '#if !defined')], True) == [] and
          undefined_overrides(inc_t, [hw.replace('#if defined(MTK_ABI_SEQUOIA)', '').replace('#endif', ''), hw], True) == ['getB'])
    abi_dir = os.path.join(ROOT, 'abi')
    for b in sorted(os.listdir(abi_dir)):
        inc = open(os.path.join(abi_dir, b, 'iface_stubs.inc'), encoding='utf-8').read()
        bad = undefined_overrides(inc, sources, b.startswith('24'))
        check('abi/%s: every declared override has one definition' % b, not bad, ', '.join(bad))

    # 2. candidate list bytes
    good = 'if (useCandidate && assocTraced < 8) nativeTrace(ctl, "x", b[0x222], b[0x223]);'
    bad = 'if (assocTraced < 8) nativeTrace(ctl, "x",\n  b[0x222], b[0x223]);'
    check('sample: guarded candidate bytes are fine', not candidate_reads_unguarded(good))
    check('sample: unguarded candidate bytes are caught', len(candidate_reads_unguarded(bad)) == 2)
    check('src/native: candidate list bytes are read only when candidates are on', not candidate_reads_unguarded(req),
          '; '.join(candidate_reads_unguarded(req)))

    # 3. join state
    ok_s = '::setWCL_ASSOCIATE(x) {\n  joinDone = false;\n  runAction(gatedJoin, a);\n}\n'
    bad_s = '::setWCL_ASSOCIATE(x) {\n  runAction(gatedJoin, a);\n  joinDone = false;\n}\n'
    check('sample: join state reset before the core join is fine', not join_state_after_core_join(ok_s))
    check('sample: join state reset after the core join is caught', join_state_after_core_join(bad_s))
    keep_s = '::setWCL_ASSOCIATE(x) {\n  joinDone = false;\n  runAction(gatedJoin, a);\n  if (rc != 0) { lock; joinDone = oldDone; joinPolls = oldPolls; unlock; return 1; }\n}\n'
    lose_s = '::setWCL_ASSOCIATE(x) {\n  joinDone = false;\n  runAction(gatedJoin, a);\n  if (rc != 0) { return 1; }\n}\n'
    check('sample: old join state put back when the core refuses is fine', not join_state_lost_on_refusal(keep_s))
    check('sample: old join state lost when the core refuses is caught', join_state_lost_on_refusal(lose_s))
    check('src/native: a refused join leaves the state of an active join alone', not join_state_lost_on_refusal(req))
    fresh_s = '::serviceJoin() {\n  int result = done ? joinResult : 1;\n  if (done) memcpy(bssid, joinBssid, 6);\n}\n'
    check('sample: an answer that is asked for is fine', not old_answer_after_timeout(fresh_s))
    check('sample: an old result is caught', old_answer_after_timeout(fresh_s.replace('done ? joinResult : 1', 'joinResult')))
    check('sample: an old address is caught', old_answer_after_timeout(fresh_s.replace('if (done) memcpy', 'memcpy')))
    check('src/native: a join that timed out does not report the answer to an earlier one', not old_answer_after_timeout(req))
    check('sample: rssi flag from the unknown value is fine', not rssi_flag_on_unknown('void buildBeacon(){ f(b.rssi != -127 ? 0x4000u : 0u); }\n}\n'))
    check('sample: rssi flag from nonzero is caught', rssi_flag_on_unknown('void buildBeacon(){ f(b.rssi ? 0x4000u : 0u); }\n}\n'))
    check('src/native: a BSS with unknown rssi (-127) is not reported as having a valid one', not rssi_flag_on_unknown(req))
    lock_s = 'void WTLWirelessNativeIf::unbindCore() {\n    if (!lock) return;\n    IOLockLock(lock);\n}\n'
    check('sample: unbindCore with a guard for the lock is fine', not unbind_without_lock_guard(lock_s))
    check('sample: unbindCore without the guard is caught', unbind_without_lock_guard(lock_s.replace('if (!lock) return;', '')))
    check('src/native: unbindCore copes with a lock that init() could not allocate',
          not unbind_without_lock_guard(open(os.path.join(ROOT, 'src', 'native', 'WTLWirelessNativeIf.cpp'), encoding='utf-8').read()))
    check('src/native: setWCL_ASSOCIATE resets the join state before the core join', not join_state_after_core_join(req))
    return fails

if __name__ == '__main__':
    sys.exit(1 if main() else 0)
