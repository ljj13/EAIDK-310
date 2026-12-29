"""Each boot artifact is either absent or complete even on an interrupted install."""
import errno
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from payload import fixture, original, image, ram, dtb, digest


def run(step=0, error=0, code=0):
    p = subprocess.run([*sys.argv[2:], bundle, boot, str(step), str(error), 'boot'],
                       capture_output=True, text=True, timeout=60)
    assert p.returncode == code, (step, error, p.returncode, p.stderr)
    if not code:
        return json.loads(p.stdout)


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    bundle = fixture(root)
    boot = root/'boot'
    files = [image, ram, dtb]
    start = 1+4*int(sys.argv[1])
    for step in range(start, start+4):
        for error in (errno.ENOSPC, errno.EIO, 0):
            (boot/'dtb/rockchip').mkdir(parents=True)
            (boot/'extlinux').mkdir()
            run(step, error, 87 if error else 86)
            visible = {str(p.relative_to(root)): p.read_bytes() for p in boot.rglob('*') if p.is_file()}
            assert visible == {k: original[k] for k in files[:step//4]}
            result = run()
            assert result == {str(root/k): digest(original[k])+(' (unchanged)' if k in visible else '') for k in files}
            assert all((root/k).read_bytes() == original[k] for k in files)
            shutil.rmtree(boot)
    (boot/'dtb/rockchip').mkdir(parents=True)
    (boot/'extlinux').mkdir()
    last = root/dtb
    last.write_bytes(b'conflict')
    run(code=88)
    assert not (root/image).exists() and last.read_bytes() == b'conflict'
    last.unlink()
    last.symlink_to(bundle)
    run(code=88)
    assert not (root/image).exists() and last.is_symlink()
    last.unlink()
    run()
    inodes = [(root/k).stat().st_ino for k in files]
    assert all(v.endswith(' (unchanged)') for v in run().values())
    assert inodes == [(root/k).stat().st_ino for k in files]
