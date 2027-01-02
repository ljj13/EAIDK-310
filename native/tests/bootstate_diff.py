"""Compare both real CLIs and resulting media; never pass a block device."""
import hashlib
import json
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import zlib

legacy = Path(__file__).resolve().parents[2] / 'tests/reference/legacy-ota/eaidk-bootstate'
encode = runpy.run_path(str(legacy))['raw_encode']
diag = bytearray(512)
struct.pack_into('<8s5B3x8sQIBBBB', diag, 0, b'EA310BDG', 1, 1, 8, 1, 214,
                 b'HBD08G', 0x1d2000000, 77, 1, 1, 1, 1)
struct.pack_into('<I', diag, 508, zlib.crc32(diag[:508]))


def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').digest()


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    alias = root/'eaidk-bootstate'
    alias.symlink_to(Path(sys.argv[-1]).resolve())
    images = [root/'legacy.img', root/'native.img']
    count = 0

    def reset(a, b, breadcrumb=diag):
        for path in images:
            with path.open('wb') as f:
                for lba, data in [(0x6400,a),(0x6c00,breadcrumb),(0x7800,b)]:
                    f.seek(512*lba)
                    f.write(data)

    def check(command, *args, rc=0, device=False, human=False):
        global count
        count += 1
        native = [*sys.argv[1:-1],alias] if count%2 else [*sys.argv[1:],'bootstate']
        outputs = []
        for exe,path in zip(([sys.executable,'-B',legacy],native),images):
            before = digest(path)
            cli = [command,'--backend','raw','--raw-device' if device else '--raw-image',path,*args]
            if not human:
                cli.insert(0 if count%3 else len(cli),'--json')
            p = subprocess.run([*exe,*cli],capture_output=True,timeout=10)
            assert p.returncode == rc, (cli,exe,p.returncode,p.stderr)
            if rc or command in ('inspect','simulate'):
                assert digest(path)==before
            outputs.append(p.stdout if human or not p.stdout else json.loads(p.stdout))
        assert outputs[0]==outputs[1], (command,outputs)
        assert digest(images[0])==digest(images[1])

    reset(encode(77,0,0),encode(76,1,1))
    check('inspect','--strict')
    check('clear',device=True,rc=1)
    check('clear','--allow-block-write',device=True)
    check('arm','--label','0123456789abcdefg',rc=1)
    check('arm','--label','é',rc=1)
    check('arm','--label',"A'B\n",human=True)
    check('arm',rc=1)
    check('simulate','--boots','4')
    check('simulate','--boots','3','--bootlimit','0',human=True)
    check('clear')
    check('inspect',human=True)
    check('arm','--label=0123456789abcdef')
    broken=bytearray(encode(8,0,0))
    broken[100]^=1
    reset(broken,encode(7,1,1),diag[:-1]+b'\x01')
    check('inspect','--strict',rc=2)
    check('clear',rc=1)
    reset(bytes(512),broken)
    check('inspect',human=True)
    check('simulate','--boots','2')
    reset(encode(1,0,1),encode(1,0,0))
    check('inspect','--strict',rc=2)
    check('arm',rc=1)
    reset(encode(0xffffffff,255,1),encode(0xfffffffe,0,0))
    check('simulate','--boots','2')
    check('clear',rc=1)
    check('inspect','--backend','ext4',rc=2)
    check('arm','--raw-device',images[1],rc=2)
    check('clear','--label','invalid',rc=2)
    print(count,'bootstate CLI comparisons')
