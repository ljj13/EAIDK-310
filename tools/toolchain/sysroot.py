#!/usr/bin/env python3
"""Extract locked development files without package maintainer scripts or root."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
BASE = Path(os.environ.get('EAIDK_HOME', Path.home() / 'eaidk310')).resolve()
LOCK = HERE / 'trixie-arm64.json'


def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def package(name, record, cache):
    dest = cache / (record['SHA256'] + '.deb')
    if not dest.exists():
        for mirror in dict.fromkeys([os.getenv('DEBIAN_MIRROR', 'https://deb.debian.org/debian'),
                                     'https://snapshot.debian.org/archive/debian/20261122T000000Z']):
            with tempfile.NamedTemporaryFile(dir=cache, delete=False) as tmp:
                part = Path(tmp.name)
            try:
                cmd = ['curl', '--proto', '=https', '-fsSL', '--retry', '2', '--max-time', '180',
                       '-o', part, mirror.rstrip('/') + '/' + record['Filename']]
                if subprocess.run(cmd).returncode == 0 and digest(part) == record['SHA256']:
                    part.rename(dest)
                    break
            finally:
                part.unlink(missing_ok=True)
    if not dest.is_file() or digest(dest) != record['SHA256']:
        raise SystemExit('missing or corrupt: ' + name)
    for key, allowed in [('Architecture', ('arm64', 'all')), ('Package', (name,)),
                         ('Version', (record['Version'],))]:
        if subprocess.check_output(['dpkg-deb', '-f', dest, key], text=True).strip() not in allowed:
            raise SystemExit('invalid package field: ' + key)
    return dest


def main():
    BASE.mkdir(parents=True, exist_ok=True)
    if os.geteuid() == 0 or subprocess.check_output(
            ['findmnt', '-no', 'FSTYPE', '-T', BASE], text=True).strip() != 'ext4':
        raise SystemExit('unprivileged ext4 required')
    cache = BASE / 'cache/trixie-arm64'
    cache.mkdir(parents=True, exist_ok=True)
    # Keep the original Windows lock ID embedded in GCC, independent of checkout EOL.
    canonical = LOCK.read_text(encoding='utf-8').replace('\n', '\r\n').encode()
    target = BASE / 'sysroots' / ('trixie-arm64-' + hashlib.sha256(canonical).hexdigest()[:16])
    target.parent.mkdir(exist_ok=True)
    if target.exists():
        if (target / LOCK.name).read_text() != LOCK.read_text():
            raise SystemExit('sysroot lock mismatch')
        print(target)
        return
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        root = Path(tmp) / 'root'
        root.mkdir()
        (root / 'lib').symlink_to('usr/lib')
        (root / 'usr/lib').mkdir(parents=True)
        for name, record in json.loads(LOCK.read_text()).items():
            deb = package(name, record, cache)
            subprocess.run(['dpkg-deb', '-x', deb, root], check=True)
        for link in root.rglob('*'):
            if link.is_symlink() and link.readlink().is_absolute():
                relative = os.path.relpath(root / str(link.readlink())[1:], link.parent)
                link.unlink()
                link.symlink_to(relative)
        (root / LOCK.name).write_bytes(LOCK.read_bytes())
        root.rename(target)
    print(target)


if __name__ == '__main__':
    main()
