"""Mutate inner contracts while keeping enclosing checksums consistent."""
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tarfile
import tempfile
import zlib

release = '6.18.71-eaidk310-wifi3'
image = 'boot/Image-'+release
ram = 'boot/uInitrd-'+release
dtb = 'boot/dtb/rockchip/rk3328-eaidk-310-6.18.71-wifi3.dtb'
tree = 'root/lib/modules/'+release+'/'
mod = tree+'kernel/example.ko'
index = tree+'modules.dep'
size = 5*1024*1024+1


def words(*args):
    return struct.pack('>'+len(args)*'I', *args)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def board(child=None):
    data = b'openailab,eaidk-310\0rockchip,rk3328\0'
    if child is None:
        child = words(1)+b'soc\0'+words(2)
    tokens = words(1, 0, 3, len(data), 0)+data+child+words(2, 9)
    keys = b'compatible\0'
    return words(0xd00dfeed, 56+len(tokens)+len(keys), 56, 56+len(tokens), 40, 17, 16, 0,
                 len(keys), len(tokens))+bytes(16)+tokens+keys


def initrd():
    data = bytes(size-64)
    header = words(0x27051956, 0, 0, len(data), 0, 0, zlib.crc32(data), 0x05160300)
    header += b'initramfs-6.18.71-wifi3'.ljust(32, b'\0')
    return header[:4]+words(zlib.crc32(header))+header[8:]+data


original = {image: (bytes(56)+b'ARMdLinux version '+release.encode()+b' ').ljust(size, b'\0'),
            ram: initrd(), dtb: board(), index: b'kernel/example.ko:\n',
            mod: b'\x7fELF\x02\x01'+bytes(10)+b'\x01\x00\xb7\x00vermagic='+release.encode()+b' SMP'}


def fixture(parent, changes=None, report=None, special=''):
    data = {**original, **(changes or {})}
    info = dict(gate='PASS', deployment_enabled=True, kernel_release=release, module_files=1,
                image_sha256=digest(data[image]), uinitrd_sha256=digest(data[ram]), dtb_sha256=digest(data[dtb]))
    info.update(report or {})
    data['verification-report.json'] = json.dumps(info).encode()
    members = [dict(path=k, sha256=digest(v), size=len(v)) for k, v in data.items()]
    meta = dict(kernel_release=release, deployment_enabled=True)
    if special == 'duplicate':
        members[-1] = members[0]
    if special == 'unlisted':
        members.pop()
    if special == 'disabled':
        meta['deployment_enabled'] = False
    if special == 'digest':
        members[-2]['sha256'] = '0'*64
    if special == 'float':
        members[0]['size'] = float(size)
    manifest = json.dumps(dict(schema_version=1, metadata=meta, files=members)).encode()
    if special == 'key':
        manifest = b'{"files": [],'+manifest[1:]
    if special == 'deep':
        manifest = b'['*200+b']'*200
    if special == 'nul':
        manifest += b'\0junk'
    data['manifest.json'] = manifest
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w', format=tarfile.GNU_FORMAT) as tar:
        dirs = set()
        for name, content in data.items():
            path = Path('eaidk310-linux-'+release)/name
            for folder in reversed(path.parents):
                if folder != Path('.') and folder not in dirs:
                    dirs.add(folder)
                    entry = tarfile.TarInfo(str(folder)+'/')
                    entry.type = tarfile.DIRTYPE
                    entry.mode = 0o755
                    tar.addfile(entry)
            entry = tarfile.TarInfo(str(path))
            entry.size = len(content)
            tar.addfile(entry, io.BytesIO(content))
    archive = parent/'fixture.tar.zst'
    archive.write_bytes(subprocess.check_output(['zstd', '-q', '-c'], input=buf.getvalue()))
    return archive


def check(expected='', changes=None, report=None, special=''):
    archive = fixture(parent, changes, report, special)
    p = subprocess.run([*sys.argv[1:], archive, parent], capture_output=True, text=True, timeout=40)
    assert p.returncode == int(bool(expected)) and expected in p.stderr, (expected, p)
    if not expected:
        assert p.stdout.strip() == f'{release} 1 6 {dtb}'
    assert list(parent.iterdir()) == [archive]


def tests():
    check()
    for kind, msg in [('duplicate', 'member mismatch'), ('unlisted', 'coverage'), ('disabled', 'policy'),
                      ('digest', 'SHA256'), ('float', 'payload size'), ('key', 'duplicate metadata'),
                      ('deep', 'oversized')]:
        check(msg, special=kind)
    check('wrong board', {dtb: original[dtb].replace(b'eaidk-310', b'eaidk-311')})
    check('DTB bounds', {dtb: original[dtb][:8]+words(0xffffffff)+original[dtb][12:]})
    for broken in (words(0xdeadbeef), words(9), words(3, 4, 999, 0, 2),
                   words(3, 0xffffffff, 0, 2), words(2, 2), b''):
        check('DTB', {dtb: board(words(1)+b'soc\0'+broken)})
    check('DTB', {dtb: board(words(1, 0, 2))})
    check('DTB', {dtb: board(b'')})
    check('DTB', {dtb: board()[:40]+bytes([1])*16+board()[56:]})
    check(changes={dtb: board(words(1)+b'soc\0'+words(4,3,0,0,1)+b'cpu\0'+words(2,2))})
    check('NUL', special='nul')
    check('unexpected payload path', {dtb.replace('-wifi3', ''): board()})
    check('Image architecture', {image: original[image].replace(b'wifi3', b'wifi2')})
    check('Image architecture', {image: original[image][:-1]})
    check('uInitrd CRC', {ram: original[ram][:-1]+b'x'})
    check('uInitrd CRC', {ram: original[ram][:4]+bytes(4)+original[ram][8:]})
    check('module architecture', {mod: original[mod].replace(b'wifi3', b'wifi2')})
    check('unindexed', {index: b'kernel/example.ko: missing.ko\n'})
    check('unexpected payload path', {mod.replace('wifi3', 'wifi2'): original[mod]})
    check('build path leak', {'deploy/example.txt': b'/home/Fog/eaidk310-kernel'})
    check('build report gate', report={'gate': 'FAIL'})
    check('build report gate', report={'kernel_release': 'other'})
    check('build report hash', report={'image_sha256': '0'*64})
    check('module coverage', report={'module_files': 2})
    for f in filter(None, os.getenv('EAIDK_ARCHIVES', '').split(':')):
        subprocess.run([*sys.argv[1:], f, parent], check=True, timeout=240)
        assert list(parent.iterdir()) == [parent/'fixture.tar.zst']


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as tmp:
        parent = Path(tmp)
        tests()
