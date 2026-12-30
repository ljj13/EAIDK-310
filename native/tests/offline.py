import contextlib
import io
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
from types import SimpleNamespace

oracle = runpy.run_path(str(Path(__file__).resolve().parents[2] / 'ota/eaidk-ota'))
legacy = oracle['cmd_offline_audit']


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
