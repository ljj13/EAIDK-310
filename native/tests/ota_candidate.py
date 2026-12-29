"""Compare exact trial menu and metadata; interrupt each publication syscall."""
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

legacy = runpy.run_path(str(Path(__file__).resolve().parents[2]/'ota/eaidk-ota'))
uuid = '10000000-0000-4000-8000-000000000001'
append = 'root=UUID='+uuid+' rootwait console=ttyS2,1500000n8'
menu = 'default stable\nlabel rescue\n APPEND root=/dev/other\nlabel stable\n APPEND '+append+'\n'
digest = '1234567890abcdef'*4


def invoke(step=0, code=0):
    p = subprocess.run([*sys.argv[1:], boot, str(step)], capture_output=True, timeout=15)
    assert p.returncode == code, (step, p)
    if not code:
        assert json.loads(p.stdout) == identity and conf.read_bytes() == expected


with tempfile.TemporaryDirectory() as tmp:
    boot = Path(tmp)
    stable = boot/'extlinux/extlinux.conf'
    stable.parent.mkdir()
    stable.write_text(menu)
    conf = stable.with_name('extlinux-candidate.conf')
    for version, variant in [('6.18.71', 'wifi3'), ('6.18.55', 'wifi3'), ('6.12.108', 'zramfix1')]:
        release = version+'-eaidk310-'+variant
        dtb = 'rk3328-eaidk-310-'+version+'-'+variant+'.dtb'
        for hang in (True, False):
            plan = dict(id=release, hash=digest, uuid=uuid, hang=hang, current_default='stable',
                        extlinux_entry=dict(label='rockchip-kernel-'+release, APPEND=append,
                                            LINUX='/Image-'+release, INITRD='/uInitrd-'+release,
                                            FDT='/dtb/rockchip/'+dtb))
            (boot/'plan').write_text(json.dumps(plan))
            identity = legacy['install_candidate_conf'](boot, release, digest, dtb, hang)
            expected = conf.read_bytes()
            conf.unlink()
            invoke()
            invoke('verify')
    for step in (1, 2, 3, 4, -1, -2, -3, -4):
        conf.write_bytes(b'old')
        invoke(step, 77 if step < 0 else 1)
        assert conf.read_bytes() == (expected if abs(step) == 4 else b'old')
        assert stable.read_text() == menu
        invoke()
    for data in (expected+b' APPEND duplicate\n', expected.replace(b'-zramfix1.dtb', b'.dtb'),
                 expected.replace(digest[:12].encode(), b'abcdef012345'), b''):
        conf.write_bytes(data)
        invoke('verify', 1)
    conf.unlink()
    for change in ('stable', uuid, 'rootwait'):
        stable.write_text(menu.replace(change, 'other'))
        invoke(0, 1)
        assert not conf.exists()
    stable.write_text(menu)
    plan['uuid'] = uuid[:-1]+'2'
    (boot/'plan').write_text(json.dumps(plan))
    invoke(0, 1)
    assert not conf.exists()
