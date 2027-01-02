import contextlib
import io
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
from types import SimpleNamespace

oracle = runpy.run_path(str(Path(__file__).resolve().parents[2] / 'tests/reference/legacy-ota/eaidk-ota'))
legacy = oracle['cmd_offline_audit']


def prune_write():
    import os
    import fcntl
    import shutil
    from unittest.mock import patch
    (boot/'kernel').write_text(stable)
    fault = boot/'prune-fault'
    meta = root/'state.json'
    staging = root/'staging'
    pending = root/'.prune-intent'
    state = json.dumps(dict(state='COMMITTED', release=stable, commit_boot_id='a'*36))
    meta.write_text(state)
    base = [*sys.argv[1:-1], '--state-dir', root, '--boot-dir', boot, '--modules-dir', modules, '--json', 'prune-staging']

    def call(code, *args):
        p = subprocess.run([*base, *args], capture_output=True, timeout=15)
        assert p.returncode == code and meta.read_text() == state, (p, code)
        if not code:
            return json.loads(p.stdout)
        assert not p.stdout

    for count, (mode, rc) in enumerate([('rollback-space', 1), ('rollback-write', 1), ('prune-sync', 1),
                                        ('prune-partial', 75), ('prune-history', 76)], 1):
        for i, name in enumerate([stable, prev, rescue, 'keep', 'old', 'older']):
            tree = staging/name
            (tree/'payload').mkdir(parents=True, exist_ok=True)
            (tree/'payload'/'blob').write_bytes(b'x'*(i+1))
            os.utime(tree, (2000-i, 2000-i))
        with tempfile.TemporaryDirectory() as tmp:
            copy = Path(tmp)
            shutil.copytree(staging, copy/'staging')
            (copy/'state.json').write_text(state)
            opts = SimpleNamespace(state_dir=copy, boot_dir=boot, modules_dir=modules, yes=True, keep=1, json=True)
            output = io.StringIO()
            with contextlib.redirect_stdout(output), patch.object(os, 'uname', return_value=SimpleNamespace(release=stable)):
                assert oracle['cmd_prune_staging'](opts) == 0
            expected = json.loads(output.getvalue())
        fault.write_text(mode)
        call(rc, '--yes')
        fault.unlink()
        if mode in ('prune-partial', 'prune-history'):
            assert pending.exists() and not (staging/'old'/'payload'/'blob').exists()
            call(1)
            call(1, '--keep', '0', '--yes')
            saved = pending.read_bytes()
            pending.write_bytes(saved[:-1])
            call(1, '--yes')
            if mode == 'prune-partial':
                import hashlib
                for prefix in (b'"binding":{},', b'"extra":'+b'['*40+b']'*40+b','):
                    body = b'{'+prefix+saved[66:]
                    ambiguous = hashlib.sha256(body).hexdigest().encode()+b'\n'+body
                    pending.write_bytes(ambiguous)
                    call(1, '--yes')
                    assert pending.read_bytes()==ambiguous and (staging/'older'/'payload'/'blob').exists()
            pending.write_bytes(saved)
        if mode == 'prune-partial':
            extra = staging/'old'/'payload'/'new'
            extra.write_text('changed')
            call(1, '--yes')
            assert extra.exists()
            extra.unlink()
        with (root/'locks'/'eaidk-ota.lock').open() as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            call(1, '--yes')
        assert call(0, '--yes') == expected
        assert not pending.exists() and call(0, '--yes')['removed'] == 0
        assert sorted(p.name for p in staging.iterdir()) == sorted([stable, prev, rescue, 'keep'])
        events = list((root/'history').glob('*prune-staging.json'))
        assert len(events) == count and all(json.loads(p.read_text())['removed'] == ['old', 'older'] for p in events)


def prune():
    import os
    from unittest.mock import patch
    meta = root / 'state.json'
    staging = root / 'staging'
    (boot / 'kernel').write_text(stable)
    stale = '6.18.54-eaidk310-zramfix1'
    digest = 'ab'*32
    count = 0

    def check(keep=1, machine=True, stricter=False):
        nonlocal count
        count += 1
        opts = SimpleNamespace(state_dir=root, boot_dir=boot, modules_dir=modules, yes=False, keep=keep, json=machine)
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()), \
             patch.object(os, 'uname', return_value=SimpleNamespace(release=(boot/'kernel').read_text())):
            code = oracle['cmd_prune_staging'](opts)
        cmd = [*sys.argv[1:-1], '--state-dir', root, '--boot-dir', boot, '--modules-dir', modules]
        if machine:
            cmd.append('--json')
        cmd.append('prune-staging')
        if keep != 1:
            cmd.extend(['--keep', str(keep)])
        before = {p: (p.stat().st_size, p.stat().st_mtime_ns) for p in root.rglob('*')}
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=15)
        assert before == {p: (p.stat().st_size, p.stat().st_mtime_ns) for p in root.rglob('*')}
        assert p.returncode == (1 if stricter else code), (count, p, code)
        if not code and not stricter:
            decode = json.loads if machine else str
            assert decode(p.stdout) == decode(output.getvalue()), (count, p, output.getvalue())

    check()
    staging.mkdir()
    check()
    for i, name in enumerate([stable, prev, stale, rescue, 'same-hash', 'candidate', 'a', 'b', '.scratch']):
        tree = staging / name
        tree.mkdir()
        (tree/'file').write_bytes(b'x' * (10+i))
        if name in (stable, 'same-hash'):
            (tree/'.bundle.sha256').write_text(digest+'\n')
        os.utime(tree, (1234, 1234))
    data = dict(state='COMMITTED', release=stable, candidate_label='candidate', previous_release=stale, bundle_sha256=digest)
    for epoch in [None, Path('/proc/sys/kernel/random/boot_id').read_text().strip(), 'a'*36]:
        meta.write_text(json.dumps(dict(data, commit_boot_id=epoch)))
        for keep in (0, 1, 10):
            check(keep)
            check(keep, False)
    check(-1)
    (boot/'kernel').write_text(prev)
    check()
    for phase in ('STAGED', 'ARMED', 'HEALTHY', 'IDLE'):
        meta.write_text(json.dumps(dict(data, state=phase)))
        check(0)
    link = staging/'a'/'.bundle.sha256'
    link.symlink_to(meta)
    check(0)
    link.unlink()
    (staging/'a'/'nested').symlink_to(meta)
    check(0, stricter=True)
    print(count, 'staging previews / refusals')


def retire():
    import shutil
    target = '6.18.54-eaidk310-zramfix1'
    tree = modules / target
    shutil.copytree(modules / prev, tree)
    old = labels[1].replace(prev, target)
    shared = f'/dtb/{prev}.dtb'
    custom = f'/dtb/{target}.dtb'
    owned = '/dtb/rockchip/rk3328-eaidk-310-6.18.54.dtb'
    for ref in (owned, custom, f'/Image-{target}', f'/uInitrd-{target}'):
        file = boot / ref[1:]
        file.parent.mkdir(exist_ok=True)
        file.write_bytes(b'fixture')
    (boot / 'kernel').write_text(stable)
    state = root / 'state.json'
    state.write_text(json.dumps(dict(state='COMMITTED', release=stable, previous_release=prev)))
    marker = tree / '.eaidk-ota-installed'
    identity = f'release={target}\nbundle=' + 'a'*64 + '\n'
    marker.write_text(identity)
    menu = good.replace(labels[1], old + '# retain\nTIMEOUT 10\n' + labels[1])
    store = oracle['StateStore'](root)
    args = [*sys.argv[1:-1], '--state-dir', root, '--boot-dir', boot, '--modules-dir', modules, 'prune-kernels']

    def check(valid, release=target, stricter=False):
        original = conf.read_text()
        graph = oracle['kernel_inventory'](boot, modules, store, stable)
        try:
            _, refs = oracle['retirement_plan'](graph, release, original, modules)
        except (ValueError, OSError):
            assert not valid and not stricter
        else:
            assert valid or stricter
        p = subprocess.run([*args, release], capture_output=True, timeout=15)
        assert p.returncode == int(not valid), p
        if valid:
            assert json.loads(p.stdout) == dict(release=release, unlink=refs, modules=str(tree),
                                                protected=graph['protected'], dry_run=True), p
        assert conf.read_text() == original and tree.is_dir()

    conf.write_text(menu.replace(custom, shared))
    check(True)
    conf.write_text(menu)
    check(False)
    conf.write_text(menu.replace(custom, owned))
    check(True)
    for name in (prev, stable, rescue, 'missing'):
        check(False, name)
    marker.write_text(identity.replace('\n', r'\n'))
    check(True)
    marker.write_text(identity.upper())
    check(False)
    marker.write_text(identity)
    rogue = tree / 'unmanaged'
    rogue.touch()
    check(False)
    rogue.unlink()
    rogue.symlink_to(marker)
    check(False)
    rogue.unlink()
    link = root / 'external'
    link.hardlink_to(marker)
    check(False, stricter=True)
    link.unlink()
    candidate.write_text(default.replace(stable, prev) + labels[1])
    check(False)
    candidate.write_text(default + labels[-1])
    conf.write_text(conf.read_text() + old.replace(custom, owned).replace('rockchip-kernel-', 'experimental-'))
    check(False)
    print('14 retirement previews including hardlink refusal')


def live():
    meta = root / 'state.json'
    kernel = boot / 'kernel'
    kernel.write_text(stable)
    extra = '6.18.54-eaidk310-zramfix1'
    store = oracle['StateStore'](root)
    count = 0

    def check(valid, stricter=False):
        nonlocal count
        count += 1
        try:
            expected = oracle['kernel_inventory'](boot, modules, store, kernel.read_text())
        except (OSError, ValueError):
            assert not valid and not stricter
        else:
            assert valid or stricter
        cmd = ['--json', 'audit'] if count % 2 else ['inventory']
        p = subprocess.run([*sys.argv[1:-1], '--state-dir', root, '--boot-dir', boot,
                            '--modules-dir', modules, *cmd], capture_output=True, timeout=15)
        assert p.returncode == int(not valid), p
        actual = json.loads(p.stdout)
        if valid:
            for key in ('boot', 'modules'):
                space = actual['available_bytes'][key]
                assert isinstance(space, int) and abs(space - expected['available_bytes'][key]) < 64 * 1024**2
                expected['available_bytes'][key] = space
            assert expected == actual, (expected, actual)
        else:
            assert actual['ok'] is False and actual['error'], actual

    check(False)
    for phase, release in [('COMMITTED', stable), ('STAGED', extra), ('ARMED', stable), ('ARMED', prev)]:
        meta.write_text(json.dumps(dict(state=phase, release=release, previous_release=prev)))
        check(phase != 'ARMED' or release == stable)
    meta.write_text(json.dumps(dict(state='ARMED', release=stable)))
    candidate.unlink()
    check(False)
    meta.write_text('{"state":"IDLE"}')
    kernel.write_text(extra)
    check(False)
    tree = modules / extra
    tree.mkdir()
    (tree / 'modules.dep').write_text('driver.ko:\n')
    (tree / 'driver.ko').write_bytes(b'driver')
    check(True)
    kernel.write_text('invalid')
    check(False)
    kernel.write_text(prev)
    check(True)
    pending = root / '.metadata-intent'
    pending.touch()
    check(False, True)
    pending.unlink()
    conf.write_text(good.replace(labels[0], ''))
    check(False, True)
    conf.write_text(good)
    for data in ('{', '{"state":"BAD"}', '{"state":"IDLE","release":"../bad"}'):
        meta.write_text(data)
        check(False)
    meta.unlink()
    meta.symlink_to(kernel)
    check(False)
    print(count, 'inventory cases including two stricter refusals')


def compare(valid):
    stream = io.StringIO()
    try:
        with contextlib.redirect_stdout(stream):
            assert legacy(SimpleNamespace(root=root)) == 0
    except (ValueError, OSError):
        assert not valid
    else:
        assert valid
    p = subprocess.run([*sys.argv[1:], root], capture_output=True, timeout=30)
    assert p.returncode == int(not valid), p
    if not valid:
        assert not p.stdout
        return
    expected, actual = json.loads(stream.getvalue()), json.loads(p.stdout)
    for key in ('modules', 'boot'):
        space = actual['available_bytes'][key]
        assert isinstance(space, int) and abs(space - expected['available_bytes'][key]) < 64 * 1024**2
        expected['available_bytes'][key] = space
    assert expected == actual, (expected, actual)


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    boot = root / 'boot'
    conf = boot / 'extlinux/extlinux.conf'
    conf.parent.mkdir(parents=True)
    modules = root / 'usr/lib/modules'
    lib = root / 'lib'
    lib.symlink_to('usr/lib')
    rescue, prev, stable = '6.12.108-eaidk310-zramfix1', '6.18.55-eaidk310-wifi3', '6.18.71-eaidk310-wifi3'
    labels = []
    for release in (rescue, prev, stable):
        tree = modules / release
        tree.mkdir(parents=True)
        (tree / 'modules.dep').write_text('test.ko:\n')
        (tree / 'test.ko').write_bytes(b'module')
        if release == rescue:
            image, initrd, dtb = [f'/rescue/{release}/{name}' for name in ('Image', 'uInitrd', 'board.dtb')]
        else:
            image, initrd, dtb = f'/Image-{release}', f'/uInitrd-{release}', f'/dtb/{release}.dtb'
        for ref in (image, initrd, dtb):
            file = boot / ref[1:]
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(ref.encode())
        labels.append(f'label rockchip-kernel-{release}\n linux {image}\n INITRD {initrd}\n FDT {dtb}\n APPEND root=UUID=fixture rw\n')
    default = f'DEFAULT rockchip-kernel-{stable}\n'
    candidate = conf.with_name('extlinux-candidate.conf')
    candidate.write_text(default + labels[-1])
    alias = labels[1].replace('rockchip-kernel-', 'experimental-')
    good = '# test\nMENU TITLE Test\nTIMEOUT 20\n' + default + ''.join(labels) + alias
    conf.write_text(good)
    if sys.argv[-1] == '--prune-write':
        prune_write()
        sys.exit(0)
    if sys.argv[-1] == '--prune':
        prune()
        sys.exit(0)
    if sys.argv[-1] == '--retire':
        retire()
        sys.exit(0)
    if sys.argv[-1] == '--live':
        live()
        sys.exit(0)
    compare(True)
    for bad in (good + default, good + alias, good + 'INCLUDE file', good + 'APPEND second',
                good + 'LABEL', good + 'LABEL empty', good.replace(default, 'DEFAULT missing\n'),
                good.replace(labels[0], ''), good.replace(f'/rescue/{rescue}/board.dtb', dtb),
                good.replace(initrd, f'/uInitrd-{prev}'), good.replace(dtb, '/dtb/../file'),
                good.replace(dtb, dtb[1:]), good.replace('FDT ', 'FDT /missing\n FDT ')):
        conf.write_text(bad)
        compare(False)
    conf.write_text(good)
    for file in (candidate, conf, boot / dtb[1:], boot / initrd[1:], modules / prev / 'test.ko'):
        data = file.read_bytes()
        file.write_bytes(b'')
        compare(False)
        file.unlink()
        file.symlink_to(boot / image[1:])
        compare(False)
        file.unlink()
        file.write_bytes(data)
    lib.unlink()
    lib.symlink_to('usr/../usr/lib')
    compare(False)
    lib.unlink()
    (root / 'usr/lib').rename(lib)
    compare(True)
