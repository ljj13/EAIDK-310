"""Sparse, unprivileged, no loop or real device."""
from pathlib import Path
import subprocess
import sys
import tempfile


def check(reason=''):
    r = subprocess.run([*sys.argv[1:], image], capture_output=True, text=True, timeout=10)
    assert r.returncode == int(bool(reason)) and reason in r.stderr, r


with tempfile.TemporaryDirectory() as tmp:
    image = Path(tmp) / 'disk'
    size = 15269888 * 512
    with image.open('w+b', buffering=0) as f:
        f.truncate(size)
        spec = 'label: gpt\nstart=32768,size=524288,type=bc13c2ff-59e6-4262-a352-b275fd6f7172\nstart=557056,size=14712799,type=L\n'
        subprocess.run(['/usr/sbin/sfdisk', image], input=spec, text=True, check=True, timeout=15)
        check()
        for offset, msg in [(450, 'protective'), (512, 'signature'), (528, 'header checksum'),
                            (1024, 'copies'), (size-512, 'signature'), (size-496, 'header checksum'),
                            (size-33*512, 'copies')]:
            f.seek(offset)
            saved = f.read(1)
            f.seek(offset)
            f.write(bytes([saved[0] ^ 1]))
            check(msg)
            f.seek(offset)
            f.write(saved)
        check()
        subprocess.run(['/usr/sbin/sfdisk', image], input=spec.replace('32768', '30720'),
                       text=True, check=True, timeout=15)
        check('unexpected boot/root')
        f.truncate(size-1)
        check('capacity')
