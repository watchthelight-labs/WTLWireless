# <wtl> project: wtlwireless | file: tests/tools/test_tools.py | author: watchthelight </wtl>
"""Tests for tools/gen_firmware.py, tools/gen_bt_firmware.py and the firmware rule of the Makefile."""
import contextlib
import hashlib
import importlib.util
import io
import os
import re
import shutil
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.dont_write_bytecode = True
fails = []


def check(ok, what):
    print(('ok   ' if ok else 'FAIL ') + what)
    if not ok:
        fails.append(what)


def load(name):
    spec = importlib.util.spec_from_file_location(name, str(ROOT / 'tools' / (name + '.py')))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def generate(mod, fw, dst):
    """run main() of a generator against the firmware folder fw; returns the exit message or None"""
    mod.FW = Path(fw) if mod.__name__ == 'gen_firmware' else Path(fw) / 'mt7925'
    try:
        mod.main(str(dst))
    except SystemExit as e:
        return str(e.code)
    return None


def swap_blob(fw, chip, name):
    """a different blob with a SHA256SUMS line that agrees with it"""
    p = Path(fw) / chip / name
    data = p.read_bytes() + b'x'
    p.write_bytes(data)
    sums = Path(fw) / chip / 'SHA256SUMS'
    lines = []
    for line in sums.read_text(encoding='utf-8').splitlines():
        if line.split()[-1].lstrip('*') == name:
            line = hashlib.sha256(data).hexdigest() + '  ' + name
        lines.append(line)
    sums.write_text('\n'.join(lines) + '\n', encoding='utf-8')


def firmware_tests(out):
    work = tempfile.mkdtemp(dir=out)
    gen = load('gen_firmware')
    for blob in gen.BLOBS:
        sym, chip, name = blob[:3]  # three fields before the pins, four after
        fw = os.path.join(work, 'fw-' + name)
        shutil.copytree(str(ROOT / 'firmware'), fw)
        if sym == gen.BLOBS[0][0]:
            check(generate(gen, fw, Path(work) / 'ok.c') is None, 'gen_firmware: the pinned blobs are taken')
        swap_blob(fw, chip, name)
        msg = generate(load('gen_firmware'), fw, Path(work) / 'swapped.c')
        check(msg is not None and 'pinned prefix' in msg, 'gen_firmware: %s swapped together with SHA256SUMS is refused' % name)
    fw = os.path.join(work, 'fw-bt')
    shutil.copytree(str(ROOT / 'firmware'), fw)
    swap_blob(fw, 'mt7925', 'BT_RAM_CODE_MT7925_1_1_hdr.bin')
    msg = generate(load('gen_bt_firmware'), fw, Path(work) / 'bt.c')
    check(msg is not None and 'pinned prefix' in msg, 'gen_bt_firmware: the same swap is refused (the reference behaviour)')

    # the Makefile rule must name every blob, or a changed blob does not regenerate the file
    mk = (ROOT / 'Makefile').read_text(encoding='utf-8').replace('\\\n', ' ')
    rule = re.search(r'^out/gen/MtkFirmware\.c:(.*)$', mk, re.M).group(1).split()
    for blob in gen.BLOBS:
        chip, name = blob[1:3]
        check('firmware/%s/%s' % (chip, name) in rule, 'Makefile: %s is a prerequisite of out/gen/MtkFirmware.c' % name)
    check('tools/gen_firmware.py' in rule, 'Makefile: the generator is a prerequisite too')


def symbol_tests(out):
    """tools/forbidden-symbols.txt through grep -E -f, the way build.sh and make check use it"""
    import subprocess
    pat = str(ROOT / 'tools' / 'forbidden-symbols.txt')
    bad = ['___cxa_atexit', '__cxa_pure_virtual', '__ZTVN10__cxxabiv117__class_type_infoE', '__Znwm', '__ZdlPv',
           '___gxx_personality_v0', '__Unwind_Resume', '___cxa_guard_acquire']
    good = ['_kmod_info', '__ZN8OSObject4initEv', '_IOLog', '__ZN11IOUserClient10gMetaClassE', '_memcpy', '_bzero',
            '__ZN9IOService5startEPS_']
    def hits(lines):
        r = subprocess.run(['grep', '-E', '-f', pat], input='\n'.join(lines) + '\n', capture_output=True, text=True)
        return r.stdout.split()
    got = hits(bad)
    check(got == bad, 'forbidden symbols: all %d C++ runtime names match' % len(bad))
    check(hits(good) == [], 'forbidden symbols: kernel and ordinary names stay quiet')
    # llvm-nm -u prints a column before the name; the Makefile keeps the last field only
    cols = ['                 U ' + n for n in bad + good]
    last = [c.split()[-1] for c in cols]
    check(hits(last) == bad, 'forbidden symbols: names taken from padded llvm-nm lines match the same way')
    check(hits(cols) == [], 'forbidden symbols: the padded lines themselves are why the old anchored pattern never fired')
    mk = (ROOT / 'Makefile').read_text(encoding='utf-8')
    sh = (ROOT / 'build.sh').read_text(encoding='utf-8')
    check('forbidden-symbols.txt' in mk and 'forbidden-symbols.txt' in sh, 'Makefile and build.sh use the same pattern file')


def unwired(scripts, makefile, workflow, readme):
    """the test scripts that make test, the CI workflow or the README do not name"""
    bad = []
    for s in scripts:
        cmd = 'bash ' + s
        for name, text in (('Makefile', makefile), ('workflow', workflow), ('README', readme)):
            if cmd not in text:
                bad.append(s + ' not in ' + name)
    return bad


def wiring_tests():
    scripts = sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / 'tests').glob('*/run.sh'))
    scripts.append('tests/run.sh')
    mk = (ROOT / 'Makefile').read_text(encoding='utf-8')
    wf = (ROOT / '.github' / 'workflows' / 'tests.yml').read_text(encoding='utf-8')
    rd = (ROOT / 'README.md').read_text(encoding='utf-8')
    check(len(scripts) >= 5, 'test wiring: found the test scripts (%d)' % len(scripts))
    check(unwired(scripts, mk, wf, rd) == [], 'test wiring: make test, the workflow and the README name every tests/*/run.sh: %s' % unwired(scripts, mk, wf, rd))
    # the check itself: a script that one of the three leaves out is reported, and a full set is quiet
    check(unwired(['tests/x/run.sh'], 'bash tests/x/run.sh', 'bash tests/x/run.sh', 'bash tests/x/run.sh') == [], 'test wiring: a script in all three places is quiet')
    check(unwired(['tests/x/run.sh'], 'bash tests/x/run.sh', 'bash tests/y/run.sh', 'bash tests/x/run.sh') == ['tests/x/run.sh not in workflow'],
          'test wiring: a script missing from the workflow is reported')


def load_kcabi(name):
    spec = importlib.util.spec_from_file_location('kcabi_' + name, str(ROOT / 'tools' / 'kcabi' / (name + '.py')))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def kcabi_tests(out):
    gen, dump = load_kcabi('genhdr'), load_kcabi('dump')
    check(Path(gen.REPO) == ROOT and Path(dump.REPO) == ROOT, 'kcabi: the default folders are inside this checkout')
    old = (ROOT / 'abi' / '25G241' / 'IO80211Controller.h').read_text(encoding='utf-8')
    fresh = re.sub(r'^// <wtl>.*', '// <wtl> project: wtlwireless | file: generated by tools/kcabi/genhdr.py | author: watchthelight </wtl>', old, count=1)
    fresh = re.sub(r'GENERATED from .*? \(macOS', 'GENERATED from ../dumps/25G241 (macOS', fresh, count=1)
    check(fresh != old and gen.same_header(old, fresh), 'kcabi: the committed banner is not a difference for genhdr.py check')
    check(not gen.same_header(old, fresh.replace('build 25G241', 'build 25G332', 1)), 'kcabi: a header of another build is a difference')
    check(not gen.same_header(old, fresh.replace('virtual ', 'virtual  ', 1)), 'kcabi: a changed line is a difference')
    err = io.StringIO()
    with contextlib.redirect_stderr(err):
        names = dump.ref_functions(os.path.join(str(out), 'no-such-dump'))
    check(names == [] and 'no-such-dump' in err.getvalue(), 'kcabi: a reference dump that is not there is named, not passed over')


def main():
    out = Path(sys.argv[1])
    firmware_tests(out)
    symbol_tests(out)
    wiring_tests()
    kcabi_tests(out)
    print('%d checks failed' % len(fails) if fails else 'tools tests: all checks passed')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
