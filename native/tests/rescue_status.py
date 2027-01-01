import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib


def write(slot, seq, armed=0, count=0):
    record = struct.pack('<8sBBBBI', b'EA310BS1', 1, count, armed, 0, seq).ljust(508, b'\0')
    with disk.open('r+b') as f:
        f.seek((0x6400, 0x7800)[slot] * 512)
        f.write(record + struct.pack('<I', zlib.crc32(record)))


def check(code, *fields):
    p = subprocess.run([*sys.argv[1:], root, disk], capture_output=True, text=True, timeout=15)
    assert p.returncode == code and all(s in p.stdout for s in fields), p
    assert 'hidden' not in p.stdout and '\x1b' not in p.stdout, p


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    disk = root / 'fixture'
    disk.touch()
    menu = root / 'boot/extlinux/extlinux.conf'
    menu.parent.mkdir(parents=True)
    content = '# 救援\nDEFAULT x\nLABEL x\n LINUX /v\n FDT /d\n INITRD /i\n APPEND root=fixture\n'
    menu.write_text(content)
    state = root / 'var/lib/eaidk-ota/state.json'
    release = '6.18.71-eaidk310-wifi3'
    marker = state.parent / 'staging' / release / '.bundle.sha256'
    marker.parent.mkdir(parents=True)
    marker.write_text('a'*64+'\n')
    data = json.dumps(dict(state='COMMITTED', updated='2026-12-28T18:00:00Z', release=release, extra='hidden'))
    state.write_text(data)
    check(1, 'unreadable or degraded', 'COMMITTED')
    write(0, 77)
    write(1, 78)
    check(0, 'default x', 'APPEND root=fixture', 'COMMITTED', 'seq=78', 'a'*16, release)
    write(1, 76, 1, 1)
    check(1, 'seq=77', 'stale armed copy')
    write(1, 78, 1)
    check(0, 'upgrade_available=1', 'seq=78')
    write(1, 78, 0, 1)
    check(1, 'degraded')
    write(1, 78)
    menu.write_text(content.replace('fixture', '\x1bhidden'))
    check(1, 'repair target', 'seq=78')
    menu.write_text(content)
    for bad in ('{', '{"state":"hidden"}', '['*128+']'*128,
                '{"state":"ARMED","state":"COMMITTED"}', data+'\0junk',
                '{"state":"IDLE","extra":{"x":1,"x":2}}',
                '{"state":"IDLE","bundle_sha256":false}', data+' '*1048576):
        state.write_text(bad)
        check(1, 'state:      unreadable', 'seq=78')
    for phase in ('ARMING','COMMITTING','RETIRING'):
        state.write_text(json.dumps(dict(state=phase, extra='x'*70000)))
        check(0, 'state:      '+phase, 'seq=78')
    state.write_text(data)
    for name in ('.metadata-intent','.prune-intent'):
        intent=state.parent/name
        intent.touch()
        check(1, 'transaction pending', 'seq=78')
        assert intent.exists() and state.read_text()==data
        intent.unlink()
    state.unlink()
    state.symlink_to(menu)
    check(1, 'state:      unreadable')
    state.unlink()
    state.write_text(data)
    marker.write_text('hidden')
    check(1, 'staged:     unreadable')
