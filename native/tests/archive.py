import hashlib
import io
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile


def compress(data):
    return subprocess.check_output(['zstd', '-q', '-c'], input=data)


def archive(entries):
    result = io.BytesIO()
    with tarfile.open(fileobj=result, mode='w', format=tarfile.GNU_FORMAT) as tar:
        for name, kind, data in entries:
            info = tarfile.TarInfo(name)
            info.type = kind
            info.size = len(data)
            if kind in (b'1', b'2'):
                info.linkname = '../../outside'
            tar.addfile(info, io.BytesIO(data))
    return result.getvalue()


def run(path, valid):
    p = subprocess.run([*sys.argv[1:], path, parent], capture_output=True, text=True, timeout=180)
    assert p.returncode == (0 if valid else 1), (path, p.stderr, p.stdout[:160])
    assert not list(parent.iterdir()) and outside.read_bytes() == b'original'
    if not valid:
        return
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    expected = {}
    with subprocess.Popen(['zstd', '-dc', path], stdout=subprocess.PIPE) as proc:
        with tarfile.open(fileobj=proc.stdout, mode='r|') as tar:
            for entry in tar:
                if entry.isfile():
                    top, name = entry.name.split('/', 1)
                    expected[name] = hashlib.sha256(tar.extractfile(entry).read()).hexdigest()
        proc.stdout.read()
        assert proc.wait() == 0
    first, *lines = p.stdout.splitlines()
    assert first == f"{top.removeprefix('eaidk310-linux-')} {digest} {len(expected)}"
    assert lines == [f'{expected[name]}  {name}' for name in sorted(expected)]


with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    parent = base / 'work'
    parent.mkdir()
    outside = base / 'outside'
    outside.write_bytes(b'original')
    target = base / 'test.tar.zst'
    prefix = 'eaidk310-linux-6.18.71-eaidk310-wifi3/'
    entries = [(prefix, b'5', b''), (prefix+'manifest.json', b'0', b'{}'),
               (prefix+'a'*110, b'0', os.urandom(131073))]
    raw = archive(entries)
    frame = compress(raw)
    target.write_bytes(frame)
    run(target, True)
    side = Path(str(target)+'.sha256')
    side.write_text('0'*64)
    run(target, False)
    side.write_text(hashlib.sha256(frame).hexdigest()+'  test.tar.zst\n')
    run(target, True)
    side.unlink()
    for bad in (frame[:-1], frame+frame, frame+b'junk', compress(raw[:1024]),
                compress(raw[:-1]+b'x'), compress(b'X'+raw[1:]), compress(archive(entries[:1]))):
        target.write_bytes(bad)
        run(target, False)
    for name in ('../outside', '/tmp/file', 'other/file', prefix+'../outside', prefix+'./file',
                 prefix+'a//b', prefix+'a'*110+'/../file', prefix+'manifest.json', prefix+'a\nb'):
        target.write_bytes(compress(archive(entries+[(name, b'0', b'bad')])))
        run(target, False)
    for kind in (b'1', b'2', b'3', b'4', b'6', b'x', b'S'):
        target.write_bytes(compress(archive(entries+[(prefix+'bad', kind, b'')])))
        run(target, False)
    for path in filter(None, os.getenv('EAIDK_ARCHIVES', '').split(':')):
        run(Path(path), True)
        print('verified all files:', Path(path).name)
