from pathlib import Path
import subprocess
import sys
import tempfile


def run(*args, code=0):
    p = subprocess.run([*sys.argv[1:], tree, *map(str, args)], capture_output=True, timeout=10)
    assert p.returncode == code, p
    return p.stdout


for fault, steps in [('unlink', 4), ('crash', 4), ('sync', 3), ('change', 7), ('interrupt', 2)]:
    for step in range(1, steps+1):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            manifest = base / 'intent'
            tree = base / 'retired'
            (tree / 'kernel').mkdir(parents=True)
            module = tree / 'kernel/test.ko'
            module.write_bytes(b'payload')
            (tree / 'modules.dep').write_bytes(b'index')
            sentinel = base / 'protected'
            sentinel.write_bytes(b'preserve')
            manifest.write_bytes(run())
            if fault == 'change':
                if step == 1:
                    module.write_bytes(b'changed')
                elif step == 2:
                    module.rename(base / 'orig')
                    module.write_bytes(b'payload')
                elif step == 3:
                    module.unlink()
                    module.symlink_to(sentinel)
                elif step == 4:
                    (base / 'alias').hardlink_to(module)
                elif step == 5:
                    (tree / 'foreign').touch()
                elif step == 6:
                    tree.rename(base / 'moved')
                    tree.mkdir()
                else:
                    module.chmod(0o666)
                run(manifest, fault, step, code=1)
                assert tree.exists()
                if step != 6:
                    assert (tree / 'modules.dep').read_bytes() == b'index'
                if step in (1, 2, 3, 4, 7):
                    assert module.exists()
                if step == 5:
                    assert (tree / 'foreign').exists()
            else:
                run(manifest, fault, step, code=73 if fault == 'crash' else 1)
                if fault == 'interrupt':
                    assert run() == manifest.read_bytes()
                run(manifest, 'retry', 0)
                assert not tree.exists()
            assert sentinel.read_bytes() == b'preserve'
print('11 interrupted deletions recovered; 7 changes rejected; 2 signal paths closed')
