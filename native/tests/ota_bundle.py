"""Compare CLI reports against the unmodified production entry point."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from payload import fixture, digest, release

legacy = [sys.executable, '-B', Path(__file__).resolve().parents[2]/'ota/eaidk-ota']
native = [*sys.argv[1:], 'ota']


def run(cmd, args, code=0):
    p = subprocess.run([*cmd, *args], capture_output=True, text=True, timeout=240,
                       env={**os.environ, 'TMPDIR': str(root)})
    assert p.returncode == code, (p.args, p.returncode, p.stdout[:300], p.stderr[:300])
    if code:
        assert p.stdout.startswith('VERIFY=FAIL:'), p
    elif p.stdout.startswith('{'):
        result = json.loads(p.stdout)
        if 'VERIFY' in result:
            assert result.pop('verified_at') and result['VERIFY'] == 'PASS'
        return result
    else:
        return p.stdout


def compare(*args, code=0):
    old, new = (run(cmd, args, code) for cmd in (legacy, native))
    assert old == new, (old, new)


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    file = fixture(root)
    compare('inspect', file)
    compare('--json', 'verify', file)
    compare('verify', file)
    compare('verify', file, '--release', 'wrong', code=2)
    side = Path(str(file)+'.sha256')
    side.write_text(digest(file.read_bytes())+'  fixture.tar.zst\n')
    compare('--json', 'verify', '--release', release, file)
    side.write_text('0'*64)
    compare('verify', file, code=2)
    side.unlink()
    compare('verify', fixture(root, {'deploy/test-6.18.72-eaidk310-wifi3.txt': b'x'}), code=2)
    file = fixture(root, special='digest')
    compare('inspect', file)
    assert run(legacy, ['--json', 'verify', file])['all_ok']
    run(native, ['--json', 'verify', file], 2)
    for bundle in filter(None, os.getenv('EAIDK_OTA_BUNDLES', '').split(':')):
        compare('inspect', bundle)
        compare('--json', 'verify', bundle, code=2 if '6.12.108-' in bundle else 0)
        print('verified parity:', Path(bundle).name)
