"""Exercise the real OTA CLIs with offline files and a sparse RAW pair."""
import hashlib
import json
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile

old = Path(__file__).resolve().parents[2] / 'tests/reference/legacy-ota'
encode = runpy.run_path(str(old / 'eaidk-bootstate'))['raw_encode']
with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    alias = base / 'eaidk-ota'
    alias.symlink_to(Path(sys.argv[-1]).resolve())
    tool = base / 'eaidk-bootstate'
    shutil.copyfile(old / tool.name, tool)
    tool.chmod(0o700)
    disk = base / 'image'
    marker = base / 'boot/eaidk-ota/BACKEND'
    marker.parent.mkdir(parents=True)
    state = base / 'state'
    history = state / 'history'
    history.mkdir(parents=True)
    meta = state / 'state.json'
    meta.write_text(json.dumps(dict(state='COMMITTED', release='fixture', updated='2026-01-01T00:00:00+00:00')))
    flags = ['--state-dir', state, '--boot-dir', base / 'boot', '--raw-device', disk, '--bootstate-tool', tool]
    count = 0

    def check(cmd, *options, rc=0, selected=None):
        global count
        count += 1
        current = [*sys.argv[1:-1], alias] if count % 2 else [*sys.argv[1:], 'ota']
        results = []
        for exe in ([sys.executable, '-B', old / 'eaidk-ota'], current):
            p = subprocess.run([*exe, *flags, *options, cmd], capture_output=True, timeout=15)
            assert p.returncode == rc, p
            if not rc:
                results.append(json.loads(p.stdout) if '--json' in options else p.stdout)
        if not rc:
            if isinstance(results[0], dict) and 'tool_version' in results[0]:
                # This is a cross-version differential: the retired reference
                # keeps its historical version while the native utility reports
                # the formal release version. All other output stays identical.
                assert results[0]['tool_version'] == '0.1.0', results[0]
                assert results[1]['tool_version'] == '1.0.0', results[1]
                results[0]['tool_version'] = results[1]['tool_version']
            assert results[0] == results[1], results
            if selected is not None:
                assert results[1]['bootstate']['selected'] == selected

    check('history', '--json')
    for i in range(25):
        (history / f'{i:02}.json').write_text(json.dumps({'at':str(i), 'from':'STAGED', 'to':'ARMED'}))
    (history / 'bad.json').write_text('{')
    check('history')
    check('history', '--json')
    for release in ['z', 'a']:
        d = state / 'staging' / release
        d.mkdir(parents=True)
    (d / '.bundle.sha256').write_text('a'*64+'\n')
    check('status')
    check('status', '--json', '--backend=raw')
    check('status', '--backend', 'ext4', rc=2)
    check('retire', rc=2)
    for suffix in [b'\r\n', b'\x00', b'\n\n', b'', b'\n']:
        marker.write_bytes(b'RawBootstateBackend 1' + suffix)
        check('status', '--json')
    check('status', '--json', '--backend', 'none')
    for b, selected in [(encode(78, 0, 0), 1), (encode(76, 1, 1), 0), (bytes(512), 0), (encode(77, 0, 1), -1)]:
        with disk.open('wb') as stream:
            stream.seek(0x6400*512)
            stream.write(encode(77, 0, 0))
            stream.seek(0x7800*512)
            stream.write(b)
        digest = hashlib.sha256(disk.read_bytes()).digest()
        check('status', '--json', selected=selected)
        check('status')
        assert hashlib.sha256(disk.read_bytes()).digest() == digest

    def refused(cmd):
        p = subprocess.run([*sys.argv[1:], 'ota', *flags, '--json', cmd], capture_output=True, timeout=10)
        assert p.returncode == 1 and not p.stdout, p

    (history / 'linked.json').symlink_to(meta)
    refused('history')
    (state / 'staging/link').symlink_to(base)
    refused('status')
    (state / 'staging/link').unlink()
    meta.write_text('{')
    refused('status')
    print(count, 'query comparisons and 3 safety regressions passed')
