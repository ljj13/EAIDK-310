"""Read-only same-release evidence: no staged state, no block device or authorization."""
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
from payload import fixture, digest, release, image, ram, dtb, mod

legacy = runpy.run_path(str(Path(__file__).resolve().parents[2]/'ota/eaidk-ota'))
real = os.environ.get('EAIDK_KNOWN_GOOD_FIXTURE')
uuid = '10000000-0000-4000-8000-000000000001'
append = 'root=UUID='+uuid+' rootwait console=ttyS2,1500000n8'
label = 'rockchip-kernel-'+release
with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    scratch = base/'scratch'
    scratch.mkdir(mode=0o700)
    file = base/'bundle.tar.zst'
    if real:
        shutil.copyfile(real, file)
        pin = 'fa55a65bc64d16ca6e60539ed51d5a22fef71efb530c69195cd4ffde4ae988dc'
    else:
        fixture(base).replace(file)
        pin = digest(file.read_bytes())
    assert digest(file.read_bytes()) == pin
    subprocess.run(['tar', '--zstd', '-xf', file, '--strip-components=1', '-C', base], check=True)
    boot = base/'boot'
    (base/'root/lib/modules').rename(base/'modules')
    modules = base/'modules'/release
    (modules/'.eaidk-ota-installed').write_text(f'release={release}\nbundle={pin}\n')
    (boot/'extlinux').mkdir()
    stable = boot/'extlinux/extlinux.conf'
    stable.write_text(f'default {label}\nlabel {label}\n LINUX {image[4:]}\n INITRD {ram[4:]}\n'
                      f' FDT {dtb[4:]}\n APPEND {append}\n')
    identity = legacy['install_candidate_conf'](boot, release, pin, Path(dtb).name, False)
    trial = boot/'extlinux/extlinux-candidate.conf'
    record = {str(p): digest(p.read_bytes()) for p in (base/image, base/ram, base/dtb, trial)}
    record[str(modules)] = digest((modules/'modules.dep').read_bytes())+f' ({2749 if real else 1} modules)'
    state = dict(state='COMMITTED', release=release, bundle_sha256=pin, installed=record)

    def invoke(code, **changes):
        plan = dict(state=state, pin=pin, uuid=uuid, append=append)
        plan.update(changes)
        (boot/'plan').write_text(json.dumps(plan))

        def snapshot():
            return {p: (p.stat().st_ino, p.stat().st_mtime_ns, digest(p.read_bytes()))
                    for root in (boot, modules) for p in root.rglob('*') if p.is_file()}

        before = snapshot()
        proc = subprocess.run([*sys.argv[1:], boot, 'files'], capture_output=True, timeout=300)
        assert proc.returncode == code, proc
        if not code:
            assert json.loads(proc.stdout) == identity
        assert before == snapshot() and not list(scratch.iterdir())

    invoke(0)
    if not real:
        invoke(1, state=dict(state, state='STAGED'))
        invoke(1, pin='0'*64)
        invoke(1, pin='0'*64, state=dict(state, bundle_sha256='0'*64))
        invoke(1, append=append+' debug')
        invoke(1, uuid=uuid[:-1]+'2')
        for key in record:
            invoke(1, state=dict(state, installed={**record, key: '0'*64}))
        for p in (base/image, base/ram, base/dtb, modules/'kernel'/Path(mod).name,
                  modules/'.eaidk-ota-installed', trial):
            original = p.read_bytes()
            p.write_bytes(original+b'x')
            invoke(1)
            p.write_bytes(original)
        invoke(0)
