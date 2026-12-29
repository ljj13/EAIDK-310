"""Exercise the dispatcher with only the physical console, clock and disk replaced at link time."""
import fcntl
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from payload import fixture, release, digest

native = [*sys.argv[1:-1], 'ota']
test = [*sys.argv[1:-2], sys.argv[-1]]
stable = 'rockchip-kernel-6.18.55-eaidk310-wifi3'
uuid = '10000000-0000-4000-8000-000000000001'
menu = f'DEFAULT {stable}\nLABEL {stable}\n LINUX /Image-old\n APPEND root=UUID={uuid} rootwait\n'


def run(*args, code=0, cmd=test):
    p = subprocess.run([*cmd, *opts, *args], capture_output=True, text=True, timeout=240)
    assert p.returncode == code, (p.args, p.returncode, p.stdout, p.stderr)
    assert ('INSTALL=PASS' in p.stdout) == (not code and str(args[0]).startswith('install-candidate'))
    return p.stdout


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    state, boot, modules = root/'state', root/'boot', root/'modules'
    opts = ['--state-dir', state, '--boot-dir', boot, '--modules-dir', modules,
            '--run-dir', root/'run', '--config-dir', root]
    modules.mkdir()
    (boot/'dtb/rockchip').mkdir(parents=True)
    (boot/'extlinux').mkdir()
    conf = boot/'extlinux/extlinux.conf'
    conf.write_text(menu)
    raw = boot/'raw'
    subprocess.run([*test, 'image', raw], check=True)
    original = raw.read_bytes()
    bundle = Path(os.environ['EAIDK_INSTALL_FIXTURE']) if 'EAIDK_INSTALL_FIXTURE' in os.environ else fixture(root)
    run('stage', bundle, cmd=native)
    meta = state/'state.json'
    sha = json.loads(meta.read_text())['bundle_sha256']
    install = 'install-candidate'
    run(install, code=3)
    run('authorize-local', '--stable', stable, '--candidate', release, '--bundle-sha256', sha)
    run(install, code=3)
    (root/'allow-boot-mutation').touch()
    run('--backend', 'none', install, code=3)
    with (state/'locks/eaidk-ota.lock').open() as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        run(install, code=1)
    with raw.open('r+b') as f:
        f.seek(0x6400*512)
        f.write(b'!')
    run(install, code=5)
    raw.write_bytes(original)
    conf.write_text(menu.replace(uuid, uuid[:-1]+'2'))
    run(install, code=5)
    conf.write_text(menu)
    assert not list(modules.iterdir()) and not list(boot.glob('Image-*'))

    def contract(ok, running=uuid):
        before = meta.read_bytes(), raw.read_bytes(), sorted((state/'history').iterdir())
        p = subprocess.run([*test, 'contract', state, boot, modules, running], capture_output=True, timeout=240)
        assert p.returncode == (0 if ok else 3), (p.stdout, p.stderr)
        assert before == (meta.read_bytes(), raw.read_bytes(), sorted((state/'history').iterdir()))
        if ok:
            assert json.loads(p.stdout) == entry
        else:
            assert not p.stdout

    contract(False)
    for cmd in (install, install, install+'-hang-test'):
        out = run(cmd)
        data = json.loads(meta.read_text())
        assert data['state'] == 'STAGED' and len(data['installed']) == 5
        entry = data['candidate_identity']
        text = Path(entry['conf']).read_text()
        assert digest(text.encode()) == entry['conf_sha256'] and uuid in text
        assert ('eaidk_ota_hang_test=1' in text) == (cmd != install)
        assert all(f'  {k}  {v[:16]}…' in out for k, v in data['installed'].items())
        assert (modules/release/'modules.dep').is_file() and conf.read_text() == menu
        assert raw.read_bytes() == original
        contract(True)
    if 'EAIDK_INSTALL_FIXTURE' not in os.environ:
        contract(False, uuid[:-1]+'2')
        candidate = Path(entry['conf'])
        for path in [candidate, modules/release/'modules.dep', modules/release/'.eaidk-ota-installed',
                     *(boot/entry['parsed'][k].lstrip('/') for k in ('linux', 'initrd', 'fdt'))]:
            saved = path.read_bytes()
            path.unlink()
            contract(False)
            assert not path.exists()
            bad = bytes([saved[0] ^ 1])+saved[1:] if saved else b'!'
            path.write_bytes(bad)
            contract(False)
            assert path.read_bytes() == bad
            path.write_bytes(saved)
        conf.write_text(menu.replace('rootwait', 'rootwait quiet'))
        contract(False)
        conf.write_text(menu)
        for key in ('marker', 'stable_default', 'bundle_sha256', 'conf_sha256'):
            changed = json.loads(json.dumps(data))
            changed['candidate_identity'][key] += 'x'
            meta.write_text(json.dumps(changed))
            contract(False)
        changed = json.loads(json.dumps(data))
        changed['installed'][str(boot/('Image-'+release))] += 'x'
        meta.write_text(json.dumps(changed))
        contract(False)
        meta.write_text(json.dumps(data))
        contract(True)
    (modules/release/'modules.dep').unlink()
    before = meta.read_bytes()
    run(install, code=1)
    assert meta.read_bytes() == before and Path(entry['conf']).read_text() == text
