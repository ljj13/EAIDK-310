"""Exercise the standalone store without executing an unverified candidate."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

program = sys.argv[1:-1]
binary = Path(sys.argv[-1]).read_bytes()
digest = lambda b: hashlib.sha256(b).hexdigest()

with tempfile.TemporaryDirectory(dir='/root' if os.geteuid()==0 else None) as tmp:
    root = Path(tmp)
    store = root/'store'
    store.mkdir()
    src = root/'candidate'
    link = store/'eaidk'

    def run(*args, reject=False):
        p = subprocess.run([*program, store, *args], text=True, capture_output=True, timeout=15)
        assert p.returncode == int(reject), (args, p)
        return p.stdout

    def install(data):
        src.write_bytes(data)
        pin = digest(data)
        run('install', src, pin)
        run('verify', pin)
        return pin

    src.write_bytes(binary)
    run('install', src, '0'*64, reject=True)
    run('verify', '../escape', reject=True)
    a = install(binary)
    run('activate', a)
    if Path(program[-1]).name == 'versions-fault':
        src.write_bytes(binary+b'interrupted')
        pin = digest(src.read_bytes())
        for fault, rc in [('space', 1), ('install', 71), ('activate', 72)]:
            args = ['install', src, pin]
            if fault == 'activate':
                run(*args)
                args = ['activate', pin]
            p = subprocess.run([*program, store, *args], timeout=15,
                               env=dict(os.environ, TEST_VERSION_FAULT=fault))
            assert p.returncode == rc, (fault, p)
            assert digest(link.read_bytes()) == a
            if fault != 'activate':
                assert not (store/pin).exists()
                run('check')
            else:
                run('check', reject=True)
                run('remove', a, reject=True)
                run('repair', pin)
                assert digest(link.read_bytes()) == pin
                run('rollback', a)
                run('remove', pin)
                run('check')
    b = install(binary+b'fixture-b')
    c = install(binary+b'fixture-c')
    for fault in ('missing', 'corrupt', 'mode', 'link', 'manifest', 'missing-link'):
        run('activate', b)
        assert digest(link.read_bytes()) == b
        listing = run('list')
        assert f'current={b}' in listing and f'previous={a}' in listing and c in listing
        for pin in (a, b):
            run('remove', pin, reject=True)
        target = store/b/'eaidk'
        if fault == 'missing': target.unlink()
        if fault == 'corrupt': target.write_bytes(b'broken')
        if fault == 'mode': target.chmod(0o644)
        if fault == 'manifest': (store/b/'manifest').write_text('bad')
        if fault in ('link', 'missing-link'):
            link.unlink()
            if fault == 'link': link.symlink_to('../broken')
        run('check', reject=True)
        run('rollback', c, reject=True)
        run('rollback', a)
        run('check')
        assert digest(link.read_bytes()) == a
        if fault not in ('link', 'missing-link'):
            run('remove', b)
            install(binary+b'fixture-b')
    run('remove', c)
    assert not (store/c).exists()
    print('restored', a, 'after six faults')
