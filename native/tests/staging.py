import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

profile, revision, *runner, binary = sys.argv[1:]
tool = Path(__file__).resolve().parents[1]/'staging.py'
build = Path(binary).parent


def run(*args, code=0):
    p = subprocess.run([*runner, *args], capture_output=True, timeout=8)
    assert p.returncode == code, p
    return p.stdout, p.stderr


def stage(action, target, ok=True):
    env = dict(os.environ, DESTDIR=str(target))
    p = subprocess.run([sys.executable, '-B', tool, action, build], env=env, capture_output=True, timeout=8)
    assert (p.returncode == 0) == ok, p
    if ok:
        return json.loads(p.stdout)


with tempfile.TemporaryDirectory() as temp:
    base = Path(temp)
    root = base/'stage'
    root.mkdir(mode=0o700)
    alias = base/'alias'
    alias.symlink_to(root)
    for invalid in ('', '/', '.', alias):
        stage('install', invalid, False)
    manifest = stage('install', root)
    stage('install', root, False)
    assert manifest == stage('verify', root)
    exe = root/'usr/local/bin/eaidk'
    info = json.loads(run(exe, 'version', '--json')[0])
    assert info['revision'] == revision and info['profile'] == profile and info['raw_abi'] == 1
    names = run(exe, 'list')[0].decode().splitlines()
    assert names == info['applets'] and len(names) == (3 if profile == 'Rescue' else 5)
    for name in names:
        link = root/'usr/local/sbin'/f'eaidk-{name}'
        direct = run(exe, name, '--help')
        assert any(direct) and direct == run(link, '--help')
    if profile == 'Rescue':
        for name in ('ota', 'wg'):
            run(exe, name, '--help', code=127)
    else:
        for op in ('status', 'recover', 'uninstall'):
            assert b'root required' in run(exe, 'wg', op, code=1)[1]
    sentinel = root/'keep'
    sentinel.touch()
    stage('uninstall', root, False)
    sentinel.unlink()
    link.unlink()
    link.symlink_to('/bin/false')
    stage('uninstall', root, False)
    link.unlink()
    link.symlink_to('../bin/eaidk')
    exe.chmod(0o644)
    stage('uninstall', root, False)
    exe.chmod(0o755)
    assert stage('uninstall', root) == manifest and not any(root.iterdir())
