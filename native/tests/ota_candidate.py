"""Compare exact trial menu and metadata; interrupt each publication syscall."""
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

legacy = runpy.run_path(str(Path(__file__).resolve().parents[2]/'tests/reference/legacy-ota/eaidk-ota'))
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
        label = plan['extlinux_entry']['label']
        same = (f'default {label}\nlabel {label}\n' + ''.join(
            f' {key} {val}\n' for key, val in plan['extlinux_entry'].items() if key != 'label'))
        before = identity
        identity = dict(before, stable_default=label)
        stable.write_text(same)
        (boot/'original').write_text(same)
        (boot/'plan').write_text(json.dumps(dict(plan, current_default=label,
            extlinux_entry=dict(plan['extlinux_entry'], note='informational'))))
        invoke('known-good')
        invoke(0, 1)  # ordinary upgrade must still reject same-version publication
        for bad in (same.replace(dtb, 'variant.dtb'), same.replace('rootwait', 'ro'),
                    same.replace('/Image-', '/Other-'), same.replace('/uInitrd-', '/old-'),
                    same + 'label '+label+'-test\n APPEND root=/dev/other\n'):
            stable.write_text(bad)
            (boot/'original').write_text(bad)
            invoke('known-good', 1)
            assert stable.read_text() == bad and conf.read_bytes() == expected
        stable.write_text(same)
        invoke('known-good', 1)  # snapshot drift
        (boot/'original').write_text(same)
        for bad in (expected.replace(b' eaidk_ota_trial=', b' eaidk_ota_hang_test=1 eaidk_ota_trial='),
                    expected.replace(digest[:12].encode(), b'abcdef012345'), expected+b'\n'):
            conf.write_bytes(bad)
            invoke('known-good', 1)
            assert conf.read_bytes() == bad and stable.read_text() == same
        identity = before
        conf.write_bytes(expected)
        stable.write_text(menu)
        (boot/'plan').write_text(json.dumps(plan))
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

    old = ('# default is not a directive\ndefault stable\nlabel rescue\n LINUX /rescue/Image\n'
           ' INITRD /rescue/uInitrd\n FDT /rescue/base.dtb\n APPEND root=/dev/other\n'
           'label stable\n LINUX /Image-old\n INITRD /uInitrd-old\n FDT /old.dtb\n APPEND '+append+'\n')
    original = boot/'original'
    original.write_text(old)
    stable.write_text(old)
    plan['uuid'] = uuid
    (boot/'plan').write_text(json.dumps(plan))
    for field in ('LINUX', 'INITRD', 'FDT'):
        path = boot/plan['extlinux_entry'][field][1:]
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b'payload')
    invoke()
    label = legacy['_promote_extlinux_default'](boot, release)
    promoted = stable.read_bytes()
    assert label == 'rockchip-kernel-'+release and b'eaidk_ota_' not in promoted
    decoy = path.with_name('aaa-6.12.108-zramfix1.dtb')
    decoy.write_bytes(b'decoy')
    for step in (1, 2, 3, 4, -1, -2, -3, -4):
        stable.write_text(old)
        invoke('promote:'+str(step), 77 if step < 0 else 1)
        assert stable.read_bytes() == (promoted if abs(step) == 4 else old.encode())
        invoke('promote:0')
        assert stable.read_bytes() == promoted
        invoke('promote:0')
        assert stable.read_bytes() == promoted
    stable.write_text(old+'# concurrent edit\n')
    invoke('promote:0', 1)
    assert stable.read_text() == old+'# concurrent edit\n'
    for bad in (old+'default stable\n', old+'label '+label+'\n', old.replace(uuid, uuid[:-1]+'2'),
                old.replace(' INITRD /rescue/uInitrd\n', '')):
        original.write_text(bad)
        stable.write_text(bad)
        invoke('promote:0', 1)
        assert stable.read_text() == bad
    mixed = old.replace('default stable', '  DeFaUlt\tstable')
    original.write_text(mixed)
    stable.write_text(mixed)
    invoke('promote:0')
    assert stable.read_bytes() == promoted.replace(b'default '+label.encode(), b'  DeFaUlt\t'+label.encode())
    stable.write_text(old)
    original.write_text(old)
    path.unlink()
    invoke('promote:0', 1)
    assert stable.read_text() == old
    path.write_bytes(b'payload')
    plan['hang'] = True
    (boot/'plan').write_text(json.dumps(plan))
    identity = legacy['install_candidate_conf'](boot, release, digest, dtb, True)
    invoke('promote:0', 1)
    assert stable.read_text() == old
