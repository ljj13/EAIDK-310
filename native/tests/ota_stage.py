"""Private staging tree, crash boundaries, fresh archive replay and lock refusal."""
import errno
import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from payload import fixture, digest, release

cmd = sys.argv[1:-1]+['ota']
fault = sys.argv[1:-2]+[sys.argv[-1]]
legacy = [sys.executable, '-B', Path(__file__).resolve().parents[2]/'tests/reference/legacy-ota/eaidk-ota']


def run(args, code=0):
    p = subprocess.run(args, capture_output=True, text=True, timeout=300, env={**os.environ, 'TMPDIR': str(root)})
    assert p.returncode == code, (p.args, p.returncode, p.stdout, p.stderr)
    assert ('STAGE=PASS' in p.stdout) == (code == 0)
    return p.stdout


def hashes(path):
    return {f.relative_to(path): digest(f.read_bytes()) for f in path.rglob('*') if f.is_file()}


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    file = fixture(root)
    state = root/'state'
    meta = state/'state.json'
    target = state/'staging'/release
    args = ['--state-dir', state, 'stage', file]
    initial = run(legacy+args)
    repeat = run(legacy+args)
    expected = hashes(target)
    shutil.rmtree(state)
    assert run(cmd+args) == initial and run(cmd+args) == repeat
    assert hashes(target) == expected
    original = meta.read_bytes()
    with (state/'locks/eaidk-ota.lock').open() as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        run(cmd+args, 1)
    module = next(target.rglob('*.ko'))
    data = module.read_bytes()
    module.write_bytes(b'bad')
    run(cmd+args, 1)
    module.unlink()
    module.symlink_to(file)
    run(cmd+args, 1)
    module.unlink()
    module.write_bytes(data)
    fixture(root, {'deploy/test.txt': b'other'})
    run(cmd+args, 5)
    fixture(root, special='digest')
    run(cmd+args, 2)
    assert meta.read_bytes() == original and hashes(target) == expected
    fixture(root)
    for poison in ({'manifest_sha256': '0'*64}, {'state': 'FAILED', 'candidate_identity': {}}):
        meta.write_text(json.dumps({**json.loads(original), **poison}))
        run(cmd+args, 5)
    for phase in ('ARMED', 'BOOTING', 'HEALTH_PENDING', 'HEALTHY', 'ROLLBACK_PENDING', 'COMMITTED'):
        meta.write_text(json.dumps({**json.loads(original), 'state': phase}))
        run(cmd+args, 5)
        assert json.loads(meta.read_text())['state'] == phase
    shutil.rmtree(state)
    state.mkdir()
    (state/'staging').symlink_to(root)
    run(cmd+args, 1)
    shutil.rmtree(state)
    state.mkdir()
    meta.write_text(json.dumps({'state': 'COMMITTED', 'release': '6.18.55-eaidk310-wifi3',
                                'installed': {'old': 'old'}, 'candidate_identity': {'stale': True}}))
    run(cmd+args)
    fresh = json.loads(meta.read_text())
    assert fresh['previous_release'] == '6.18.55-eaidk310-wifi3'
    assert 'candidate_identity' not in fresh and 'installed' not in fresh
    shutil.rmtree(state)
    for error in (0, errno.EIO, errno.ENOSPC):
        # First extraction write, directory rename, source and destination
        # directory fsyncs, metadata intent fsync and parent barrier.
        for step in range(1, 7):
            run([*fault, state, file, str(step), str(error)], 86 if not error else 2 if step == 1 else 87)
            assert not meta.exists()
            assert target.exists() == (step >= 3)
            if target.exists():
                assert hashes(target) == expected
            run(cmd+args)
            assert hashes(target) == expected
            assert json.loads(meta.read_text())['state'] == 'STAGED'
            assert len(list((state/'history').glob('*.json'))) == 1
            assert not list((state/'.stage-work').iterdir())
            shutil.rmtree(state)
    for bundle in filter(None, os.getenv('EAIDK_STAGE_BUNDLES', '').split(':')):
        args[-1] = bundle
        run(cmd+args)
        assert 'idempotent' in run(cmd+args)
        record = json.loads(meta.read_text())
        tree = state/'staging'/record['release']
        actual = hashes(tree)
        assert actual.pop(Path('manifest.json')) == record['manifest_sha256']
        assert actual.pop(Path('.bundle.sha256')) == digest((digest(Path(bundle).read_bytes())+'\n').encode())
        assert actual == {Path(e['path']): e['sha256'] for e in json.loads((tree/'manifest.json').read_text())['files']}
        print(record['release'], len(actual), 'verified')
        shutil.rmtree(state)
