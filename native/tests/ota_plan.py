"""Read-only planning: compare the actual Python CLI and validate staged bindings."""
import fcntl
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from payload import fixture, release

legacy = [sys.executable, '-B', Path(__file__).resolve().parents[2]/'tests/reference/legacy-ota/eaidk-ota']
native = [*sys.argv[1:], 'ota']
append = 'root=UUID=10000000-0000-4000-8000-000000000001 rootwait console=ttyS2,1500000n8'
menu = ('DEFAULT stable\nLABEL rescue\n LINUX /rescue/Image\n APPEND root=/dev/other\n'
        'LABEL stable\n LINUX /Image-old\n APPEND '+append+'\n')


def run(cmd=native, code=0, machine=True):
    args = cmd + opts + (['--json'] if machine else []) + ['plan-install', kernel]
    p = subprocess.run(args, text=True, capture_output=True, timeout=300)
    assert p.returncode == code, (args, p.returncode, p.stdout, p.stderr)
    if code == 5 or not p.stdout.startswith('{'):
        return re.sub(r'available \d+', 'available N', p.stdout)
    plan = json.loads(p.stdout)
    for key in ('available_boot_bytes', 'available_rootfs_bytes', 'available_boot_mib'):
        assert type(plan.pop(key)) is int
    return plan


def compare():
    before = {p: (p.stat().st_size, p.stat().st_mtime_ns) for p in root.rglob('*')}
    old, new = run(legacy), run()
    assert old == new and new['extlinux_entry']['APPEND'] == append, (old, new)
    assert not new['default_will_change'] and new['space_ok']
    assert before == {p: (p.stat().st_size, p.stat().st_mtime_ns) for p in root.rglob('*')}
    return new


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    state, boot, modules = root/'state', root/'boot', root/'modules'
    opts = ['--state-dir', state, '--boot-dir', boot, '--modules-dir', modules]
    modules.mkdir()
    conf = boot/'extlinux/extlinux.conf'
    conf.parent.mkdir(parents=True)
    conf.write_text(menu)
    kernel = release
    archive = fixture(root)
    stage = native+opts+['stage', archive]
    subprocess.run(stage, check=True)
    staged = state/'staging'/kernel
    metadata = state/'state.json'
    original = json.loads(metadata.read_text())
    for key, value, error in [('bundle_sha256', None, 'bundle binding'),
                              ('manifest_sha256', 42, 'manifest binding'),
                              ('manifest_sha256', None, 'original verified bundle')]:
        historical = dict(original)
        if value is None:
            del historical[key]
        else:
            historical[key] = value
        metadata.write_text(json.dumps(historical))
        before = metadata.read_bytes()
        p = subprocess.run(native+opts+['--json', 'plan-install', kernel], capture_output=True, text=True, timeout=15)
        assert p.returncode == 1 and error in p.stderr and 'json.exception' not in p.stderr, p
        assert metadata.read_bytes() == before
    # Only a fresh verification of the original archive can bind this legacy tree.
    module = next(staged.rglob('*.ko'))
    saved = module.read_bytes()
    module.write_bytes(saved+b'x')
    assert subprocess.run(stage, timeout=15).returncode == 1 and metadata.read_bytes() == before
    module.write_bytes(saved)
    subprocess.run(stage, check=True, timeout=15)
    rebound = json.loads(metadata.read_text())
    assert all(rebound[k] == original[k] for k in ('manifest_sha256','bundle_sha256','release','state'))
    plan = compare()
    assert run(legacy, machine=False) == run(machine=False)
    assert plan['extlinux_entry']['FDT'].endswith('6.18.71-wifi3.dtb')
    image = Path(plan['would_install']['image'])
    shutil.copyfile(staged/'boot'/image.name, image)
    assert compare()['required_boot_bytes'] < plan['required_boot_bytes']
    image.write_bytes(b'conflict')
    for cmd in (native, legacy):
        run(cmd, 5)
    image.unlink()
    image.symlink_to(staged/'boot'/image.name)
    run(code=1)
    image.unlink()
    for bad in ('', 'root=/dev/wrong', 'root=UUID=bad', append+' '+append, append+' eaidk_ota_trial=test'):
        conf.write_text(menu.replace(append, bad))
        run(code=1)
    conf.write_text(menu+'LABEL rockchip-kernel-'+kernel+'\n')
    run(code=5)
    conf.write_text(menu)
    with (state/'locks/eaidk-ota.lock').open() as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        run(code=1)
    for p in (staged/'manifest.json', staged/'.bundle.sha256', next(staged.rglob('*.ko')), next(staged.rglob('*.dtb'))):
        data = p.read_bytes()
        p.write_bytes(data+b'x')
        run(code=1)
        p.write_bytes(data)
    if os.getenv('EAIDK_PLAN_SMALL_BOOT'):
        small = Path(os.environ['EAIDK_PLAN_SMALL_BOOT'])
        assert not any(small.iterdir()) and small.is_mount()
        (small/'extlinux').mkdir()
        shutil.copy(conf, small/'extlinux')
        opts[3] = small
        result = run(code=1)
        assert result == run(legacy, 1) and not result['space_ok'] and not result['shared_filesystem']
        opts[3] = boot
    for file in filter(None, os.getenv('EAIDK_STAGE_BUNDLES', '').split(':')):
        shutil.rmtree(state)
        subprocess.run(native+opts+['stage', file], check=True, timeout=300)
        kernel = json.loads((state/'state.json').read_text())['release']
        p = compare()
        print(kernel, p['module_count'], p['required_boot_bytes'], p['required_rootfs_bytes'])
