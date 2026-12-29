"""Even uid 0 must not transition a boot from state.json alone."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

encode = runpy.run_path(str(Path(__file__).resolve().parents[2]/'ota/eaidk-bootstate'))['raw_encode']


def fingerprint(root):
    def digest(p):
        with p.open('rb') as stream:
            return hashlib.file_digest(stream, 'sha256').digest()
    return {p: digest(p) for p in root.rglob('*') if p.is_file() and not p.name.endswith('.lock')}


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    disk = root/'disk.img'
    alias = root/'eaidk-ota'
    alias.symlink_to(Path(sys.argv[-1]).resolve())
    for name in ('state', 'boot', 'modules', 'config', 'run'):
        (root/name).mkdir()
    count = 0
    for action, state in [('arm', 'STAGED'), ('try', 'STAGED'), ('arm', 'ARMED'),
                          ('rollback', 'ARMED'), ('commit', 'HEALTHY')]:
        with disk.open('wb') as stream:
            stream.seek(512*0x6400)
            stream.write(encode(77, 0, 0))
            stream.seek(512*0x7800)
            stream.write(encode(78, int(state == 'HEALTHY'), int(state != 'STAGED')))
        for backend in ('raw', 'none'):
            for release in ('short', '6.18.71-eaidk310-wifi3'):
                (root/'state/state.json').write_text(json.dumps(dict(state=state, release=release,
                    bundle_sha256='a'*64)))
                before = fingerprint(root)
                cmd = [*sys.argv[1:-1], alias] if count % 2 else [*sys.argv[1:], 'ota']
                p = subprocess.run([*cmd, '--backend', backend, '--raw-device', disk,
                    '--state-dir', root/'state', '--config-dir', root/'config', '--run-dir', root/'run',
                    '--boot-dir', root/'boot', '--modules-dir', root/'modules', action],
                    timeout=10, capture_output=True)
                assert before == fingerprint(root), (action, state, backend, release, p)
                assert p.returncode in (2, 3, 4, 5), p
                if action in ('arm', 'try', 'commit'):
                    assert p.returncode == 3, p
                count += 1
    print(f'uid={os.geteuid()} {count} denied; no RAW, state or history changes')
