from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

legacy = runpy.run_path(str(Path(__file__).resolve().parents[2] / 'tests/reference/legacy-ota/eaidk-ota'))['audit_modules']


def check(tree, expected=None):
    try:
        count = legacy(tree)
    except (ValueError, OSError):
        count = None
    assert count == expected, (tree, count)
    r = subprocess.run([*sys.argv[1:], tree], capture_output=True, timeout=30)
    assert r.returncode == int(count is None), r
    assert r.stdout == (b'' if count is None else f'{count}\n'.encode()), r


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    tree = root / 'release'
    directory = tree / 'kernel'
    directory.mkdir(parents=True)
    dep = tree / 'modules.dep'
    names = ['kernel/a.ko', 'b.ko.xz', 'c.ko.gz', 'd.ko.zst']
    for name in names:
        (tree / name).write_bytes(b'nonempty')
    good = 'kernel/a.ko: b.ko.xz c.ko.gz\nb.ko.xz: d.ko.zst\nc.ko.gz:\nd.ko.zst:\n'
    check(tree)
    for bad in ('', '\n', ':', 'missing', good + good, 'kernel/a.ko: missing.ko',
                '/a.ko:', '../a.ko:', 'kernel//a.ko:', 'kernel/./a.ko:', 'bad.ko:', 'bad.o:'):
        dep.write_text(bad)
        check(tree)
    dep.write_text(good)
    check(tree, 4)
    (tree / 'link').symlink_to(directory)
    dep.write_text('link/a.ko:')
    check(tree)
    dep.write_text(good)
    module = tree / names[0]
    module.write_bytes(b'')
    check(tree)
    module.unlink()
    module.symlink_to(tree / names[1])
    check(tree)
    module.unlink()
    module.write_bytes(b'x')
    dep.rename(root / 'outside')
    dep.symlink_to(root / 'outside')
    check(tree)
    dep.unlink()
    (root / 'outside').rename(dep)
    (root / 'alias').symlink_to(tree)
    check(root / 'alias')
    check(tree, 4)
