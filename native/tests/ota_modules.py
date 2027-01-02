"""Atomic tree publish: interrupted copy, marker, sync, rename and parent sync."""
import errno
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from payload import fixture, release, digest, original, tree, index


def run(step=0, error=0, code=0):
    p = subprocess.run([*sys.argv[1:], bundle, modules, str(step), str(error)],
                       capture_output=True, text=True, timeout=60)
    assert p.returncode == code, (step, error, p.returncode, p.stderr)
    if not code:
        assert p.stdout == digest(original[index])+' (1 modules)\n'
        assert list(modules.iterdir()) == [target]
        assert contents() == expected


def contents():
    return {str(f.relative_to(target)): f.read_bytes() for f in target.rglob('*') if f.is_file()}


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    bundle = fixture(root)
    modules = root/'modules'
    modules.mkdir()
    target = modules/release
    expected = {k[len(tree):]: v for k, v in original.items() if k.startswith(tree)}
    marker = '.eaidk-ota-installed'
    expected[marker] = f'release={release}\nbundle={digest(bundle.read_bytes())}\n'.encode()
    mapped = os.geteuid() == 0 and any(int(lo) <= 1001 < int(lo)+int(n)
        for lo, _, n in map(str.split, Path('/proc/self/gid_map').read_text().splitlines()))
    if mapped:
        os.chown(modules, -1, 1001)
        modules.chmod(0o2755)
        run(code=88)
        assert not list(modules.iterdir())
        os.chown(modules, -1, 0)
        modules.chmod(0o755)
    # Marker write, file and parent sync; three file and two directory syncs;
    # publish and module-parent sync. No incomplete release may be visible.
    for step in range(1, 11):
        for error in (errno.ENOSPC, errno.EIO, 0):
            run(step, error, 87 if error else 86)
            assert target.exists() == (step == 10)
            if target.exists():
                assert contents() == expected
            run()
            shutil.rmtree(target)
    run()
    inode = target.stat().st_ino
    run()
    assert target.stat().st_ino == inode
    if mapped:
        for item in (target, target/'modules.dep', target/marker):
            os.chown(item, -1, 1001)
            run(code=88)
            assert item.stat().st_gid == 1001 and contents() == expected
            os.chown(item, -1, 0)
        run()
    for name, data in expected.items():
        file = target/name
        file.unlink()
        run(code=88)
        file.symlink_to(bundle)
        run(code=88)
        file.unlink()
        file.write_bytes(data+b'!')
        run(code=88)
        assert file.read_bytes() == data+b'!'
        file.write_bytes(data)
    (target/'extra.ko').touch()
    run(code=88)
    shutil.rmtree(target)
    target.symlink_to(root)
    run(code=88)
    assert target.is_symlink()
