"""Exercise the dispatcher with only the physical console, clock and disk replaced at link time."""
import fcntl
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from payload import fixture, release, digest

reconcile = sys.argv[1] == '--reconcile'
rollback = sys.argv[1].removeprefix('--rollback-') if sys.argv[1].startswith('--rollback-') else ''
writing = sys.argv[1] == '--retire-write'
retire = writing or sys.argv[1] == '--retirement-gate'
routes = reconcile or rollback or retire or sys.argv[1] == '--routes'
retry_install = sys.argv[1] == '--retry'
if routes or retry_install:
    del sys.argv[1]
native = [*sys.argv[1:-1], 'ota']
test = [*sys.argv[1:-2], sys.argv[-1]]
stable = 'rockchip-kernel-6.18.55-eaidk310-wifi3'
uuid = '10000000-0000-4000-8000-000000000001'
menu = f'DEFAULT {stable}\nLABEL {stable}\n LINUX /Image-old\n APPEND root=UUID={uuid} rootwait\n'


def run(*args, code=0, cmd=test):
    p = subprocess.run([*cmd, *opts, *args], capture_output=True, text=True, timeout=240)
    assert p.returncode == code, (p.args, p.returncode, p.stdout, p.stderr)
    assert ('INSTALL=PASS' in p.stdout) == (not code and str(args[0]).startswith('install-candidate'))
    return p.stdout


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    state, boot, modules = root/'state', root/'boot', root/'modules'
    opts = ['--state-dir', state, '--boot-dir', boot, '--modules-dir', modules,
            '--run-dir', root/'run', '--config-dir', root]
    modules.mkdir()
    (boot/'dtb/rockchip').mkdir(parents=True)
    (boot/'extlinux').mkdir()
    conf = boot/'extlinux/extlinux.conf'
    conf.write_text(menu)
    raw = boot/'raw'
    subprocess.run([*test, 'image', raw], check=True)
    original = raw.read_bytes()
    bundle = Path(os.environ['EAIDK_INSTALL_FIXTURE']) if 'EAIDK_INSTALL_FIXTURE' in os.environ else fixture(root)
    run('stage', bundle, cmd=native)
    meta = state/'state.json'
    sha = json.loads(meta.read_text())['bundle_sha256']
    install = 'install-candidate'
    run(install, code=3)
    run('authorize-local', '--stable', stable, '--candidate', release, '--bundle-sha256', sha)
    run(install, code=3)
    (root/'allow-boot-mutation').touch()
    run('--backend', 'none', install, code=3)
    with (state/'locks/eaidk-ota.lock').open() as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        run(install, code=1)
    with raw.open('r+b') as f:
        f.seek(0x6400*512)
        f.write(b'!')
    run(install, code=5)
    raw.write_bytes(original)
    conf.write_text(menu.replace(uuid, uuid[:-1]+'2'))
    run(install, code=5)
    conf.write_text(menu)
    assert not list(modules.iterdir()) and not list(boot.glob('Image-*'))

    def recovery_tree():
        old = stable.removeprefix('rockchip-kernel-')
        rescue = '6.12.108-eaidk310-zramfix1'
        rescue_dir = boot/'rescue'/rescue
        rescue_dir.mkdir(parents=True)
        for item in (rescue_dir/'Image',rescue_dir/'uInitrd',rescue_dir/'board.dtb',
                     boot/f'Image-{old}',boot/f'uInitrd-{old}',boot/'old.dtb'):
            item.write_bytes(b'fixture')
        for identity in (old,rescue):
            tree = modules/identity
            tree.mkdir()
            (tree/'a.ko').write_bytes(b'module')
            (tree/'modules.dep').write_text('a.ko:\n')
        menu = (f'DEFAULT {stable}\nLABEL rescue\n LINUX /rescue/{rescue}/Image\n'
                f' INITRD /rescue/{rescue}/uInitrd\n FDT /rescue/{rescue}/board.dtb\n APPEND root=UUID={uuid}\n'
                f'LABEL {stable}\n LINUX /Image-{old}\n INITRD /uInitrd-{old}\n FDT /old.dtb\n'
                f' APPEND root=UUID={uuid} rootwait\n')
        conf.write_text(menu)
        return menu, old, rescue, rescue_dir

    menu, old, rescue, rescue_dir = recovery_tree()
    if routes:
        from ota_routes import exercise
        run(install)
        (boot/'idle').touch()
        if not (reconcile or rollback or retire):
            staged = meta.read_bytes()
            history = sorted((state/'history').iterdir())
            if os.geteuid() == 0 and os.access('/proc/self/uid_map', os.R_OK):
                ranges = Path('/proc/self/uid_map').read_text().splitlines()
                if any(int(lo) <= 1001 < int(lo)+int(count) for lo, _, count in map(str.split, ranges)):
                    os.chown(modules/rescue, 1001, -1)
                    run('arm', code=3)
                    assert raw.read_bytes() == original and meta.read_bytes() == staged
                    os.chown(modules/rescue, 0, 0)
            for item in (modules, modules/rescue, modules/rescue/'a.ko', modules/old/'modules.dep'):
                mode = item.stat().st_mode
                item.chmod(mode | 0o020)
                run('arm', code=3)
                assert raw.read_bytes() == original and meta.read_bytes() == staged
                assert conf.read_text() == menu and sorted((state/'history').iterdir()) == history
                item.chmod(mode)
            for item in (rescue_dir/'Image', boot/'old.dtb', modules/old/'a.ko'):
                saved = item.read_bytes()
                item.unlink()
                run('arm', code=3)
                assert raw.read_bytes() == original and meta.read_bytes() == staged
                assert conf.read_text() == menu and sorted((state/'history').iterdir()) == history
                item.write_bytes(saved)
            # Reset after ARMING was persisted, before the conditional RAW write.
            (boot/'before-write').touch()
            run('arm', code=71)
            pending = meta.read_bytes()
            assert json.loads(pending)['state'] == 'ARMING' and raw.read_bytes() == original
            (boot/'kernel').write_text(old)
            (boot/'cmdline').write_text(f'root=UUID={uuid} rootwait\n')
            run('rollback', code=3)
            run('authorize-local', '--stable', stable, '--candidate', release, '--bundle-sha256', sha)
            run('arm', code=5)
            assert meta.read_bytes() == pending and raw.read_bytes() == original
            for field in ('arm_before', 'arm_after', 'arm_successors'):
                meta.write_text(json.dumps(json.loads(pending) | {field: 'invalid'}))
                run('rollback', code=5)
                assert raw.read_bytes() == original
            meta.write_bytes(pending)
            (boot/'cmdline').write_text(f'root=UUID={uuid} rootwait debug')
            run('rollback', code=3)
            (boot/'cmdline').write_text(f'root=UUID={uuid} rootwait\n')
            (boot/'rollback-fault').write_text('space')
            run('rollback', code=1)
            (boot/'rollback-fault').unlink()
            assert meta.read_bytes() == pending and raw.read_bytes() == original
            run('rollback')
            restored = json.loads(meta.read_text())
            assert restored['state'] == 'STAGED' and restored['previous_state'] == 'ARMING'
            assert not any(k.startswith('arm_') for k in restored)
            assert restored['candidate_identity'] == json.loads(staged)['candidate_identity']
            assert raw.read_bytes() == original and conf.read_text() == menu
            run('rollback', code=5)
            for name in ('kernel', 'cmdline', 'before-write'):
                (boot/name).unlink()
            run('authorize-local', '--stable', stable, '--candidate', release, '--bundle-sha256', sha)
        (boot/'after-write').touch()
        run('arm', code=72)
        exercise(test, root, json.loads(meta.read_text()), uuid)
        import runpy
        encode = runpy.run_path(str(Path(__file__).resolve().parents[2]/'tests/reference/legacy-ota/eaidk-bootstate'))['raw_encode']
        if rollback:
            def pair(a,b):
                data=bytearray(original)
                for sector,record in [(0x6400,a),(0x7800,b)]:
                    data[sector*512:(sector+1)*512]=encode(*record)
                return data
            a,b={
                'cancel': ((79,0,1),(78,0,0)), 'trial': ((79,0,1),(80,1,1)),
                'fallback': ((81,2,1),(80,1,1))}[rollback]
            start=pair(a,b)
            if a[0]>b[0]:
                first=pair(a,(a[0]+1,0,0))
                final=pair((a[0]+2,0,0),(a[0]+1,0,0))
            else:
                first=pair((b[0]+1,0,0),b)
                final=pair((b[0]+1,0,0),(b[0]+2,0,0))
            raw.write_bytes(start)
            (boot/'kernel').write_text(release if rollback=='trial' else old)
            cmdline=json.loads(meta.read_text())['candidate_identity']['parsed']['append'] if rollback=='trial' else f'root=UUID={uuid} rootwait'
            (boot/'cmdline').write_text(cmdline)
            if rollback=='cancel':
                (boot/'same-boot').touch()
            if rollback=='trial':
                (boot/'idle').unlink()
                (boot/'active').touch()
            before=meta.read_bytes()
            run('rollback',cmd=native,code=3)
            if rollback!='cancel': run('rollback',code=3)
            run('authorize-local','--stable',stable,'--candidate',release,'--bundle-sha256',sha)
            (boot/'cmdline').write_text(cmdline.replace(uuid,uuid[:-1]+'2'))
            run('rollback',code=3)
            (boot/'cmdline').write_text(cmdline)
            assert meta.read_bytes()==before and raw.read_bytes()==start
            fault=boot/'rollback-fault'
            for mode in ('space','write'):
                fault.write_text(mode)
                run('rollback',code=1)
                assert meta.read_bytes()==before and raw.read_bytes()==start
            fault.write_text('crash')
            run('rollback',code=73)
            assert (state/'.metadata-intent').exists() and raw.read_bytes()==start
            fault.unlink()
            (boot/'before-write').touch()
            run('rollback',code=71)
            pending=meta.read_bytes()
            assert json.loads(pending)['state']=='ROLLBACK_PENDING' and raw.read_bytes()==start
            (boot/'before-write').unlink()
            (root/'allow-boot-mutation').unlink()
            run('rollback',code=3)
            (root/'allow-boot-mutation').touch()
            raw.write_bytes(original)
            run('rollback',code=5)
            assert raw.read_bytes()==original and meta.read_bytes()==pending
            raw.write_bytes(first)
            run('rollback',code=72)
            assert raw.read_bytes()==final and meta.read_bytes()==pending
            assert 'rolled back via RawBootstateBackend' in run('rollback')
            done=json.loads(meta.read_text())
            assert done['state']=='ROLLED_BACK' and done['rollback_route']==rollback
            run('rollback',code=5)
            assert raw.read_bytes()==final and conf.read_text()==menu
            meta.write_bytes(before)
            raw.write_bytes(start)
            (boot/'after-write').unlink()
            run('rollback')
            assert raw.read_bytes()==final and conf.read_text()==menu
            # Reboot after the first clear: boot the original stable menu.
            meta.write_bytes(pending)
            raw.write_bytes(first)
            (boot/'same-boot').unlink(missing_ok=True)
            (boot/'reboot').touch()
            (boot/'idle').touch()
            (boot/'active').unlink(missing_ok=True)
            (boot/'kernel').write_text(old)
            (boot/'cmdline').write_text(f'root=UUID={uuid} rootwait')
            run('rollback',code=3)
            run('authorize-local','--stable',stable,'--candidate',release,'--bundle-sha256',sha)
            run('rollback')
            assert raw.read_bytes()==final and conf.read_text()==menu
            # Reboot before first clear: only byte-exact successors are allowed.
            meta.write_bytes(pending)
            wrong=pair((83,2,1),(82,1,1))
            raw.write_bytes(wrong)
            run('rollback',code=5)
            assert meta.read_bytes()==pending and raw.read_bytes()==wrong
            if rollback!='fallback':
                raw.write_bytes(pair((81,2,1),(80,1,1)))
                (boot/'before-write').touch()
                run('rollback',code=71)
                assert json.loads(meta.read_text())['rollback_intent']['kind']=='fallback'
                (boot/'before-write').unlink()
                run('rollback')
                assert raw.read_bytes()==pair((83,0,0),(82,0,0))
            if rollback=='cancel':
                meta.write_bytes(pending)
                raw.write_bytes(pair((79,0,1),(80,1,1)))
                run('rollback',code=3)
                assert meta.read_bytes()==pending
                (boot/'kernel').write_text(release)
                (boot/'cmdline').write_text(json.loads(before)['candidate_identity']['parsed']['append'])
                (boot/'active').touch()
                (boot/'idle').unlink()
                run('rollback')
                assert raw.read_bytes()==pair((81,0,0),(82,0,0))
            assert conf.read_text()==menu
            sys.exit(0)
        with raw.open('r+b') as disk:
            disk.seek(0x7800*512)
            disk.write(encode(80, 1, 1))
        trial = raw.read_bytes()
        initial = meta.read_bytes()
        (boot/'kernel').write_text(release)
        (boot/'cmdline').write_text(json.loads(initial)['candidate_identity']['parsed']['append'])
        health = ('--json', 'health', '--expected-release', release, '--network-retries', '1')
        if retire:
            label='rockchip-kernel-'+release
            def grant_gate(name):
                run('authorize-local','--stable',name,'--candidate',release,'--bundle-sha256',sha)
            def gate(expected=1):
                before=(meta.read_bytes(),conf.read_bytes(),raw.read_bytes())
                p=subprocess.run([*test,'retirement-gate',root],capture_output=True,timeout=10)
                assert p.returncode==expected,(p.returncode,p.stderr)
                assert before==(meta.read_bytes(),conf.read_bytes(),raw.read_bytes())
            (boot/'active').touch()
            run(*health)
            grant_gate(stable)
            (boot/'after-write').unlink()
            run('commit')
            (boot/'active').unlink()
            normal=f'root=UUID={uuid} rootwait\n'
            (boot/'cmdline').write_text(normal)
            grant_gate(label)
            gate()  # same boot despite a fresh token and clean cmdline
            (boot/'reboot').touch()
            gate()
            if writing:
                target='6.18.54-eaidk310-zramfix1'
                tree=modules/target
                tree.mkdir()
                (tree/'a.ko').write_bytes(b'module')
                (tree/'modules.dep').write_text('a.ko:\n')
                (tree/'.eaidk-ota-installed').write_text(f'release={target}\nbundle={sha}\n')
                kernel=boot/f'Image-{target}'
                initrd=boot/f'uInitrd-{target}'
                for path in (kernel,initrd):
                    path.write_bytes(b'fixture')
                before=conf.read_text()
                extra=(f'LABEL rockchip-kernel-{target}\n LINUX /Image-{target}\n INITRD /uInitrd-{target}\n'
                       f' FDT /old.dtb\n APPEND root=UUID={uuid} rootwait\n')
                full=before.replace('LABEL '+stable+'\n',extra+'LABEL '+stable+'\n')
                assert full!=before
                conf.write_text(full)
                action=('prune-kernels',target,'--yes')
                preview=json.loads(run(*action[:2]))
                current=raw.read_bytes()
                run(*action,code=1)
                grant_gate(label)
                run('--backend','none',*action,code=3)
                for protected in [old,release,rescue]:
                    run(action[0],protected,'--yes',code=1)
                for failure in ['rollback-space','rollback-write','retire-sync','rollback-crash','retire-menu','retire-crash']:
                    kind,what=failure.split('-')
                    fault=boot/(kind+'-fault')
                    fault.write_text(what)
                    run(*action,code={'rollback-crash':73,'retire-crash':74}.get(failure,1))
                    fault.unlink()
                    assert conf.read_text()==(before if failure in ('retire-menu','retire-crash') else full)
                    if failure=='retire-menu':
                        assert kernel.exists() and initrd.exists() and tree.exists()
                assert not kernel.exists() and initrd.exists() and tree.exists()
                assert json.loads(meta.read_text())['state']=='RETIRING'
                run('stage',bundle,cmd=native,code=5)
                run('prune-kernels',old,'--yes',code=1)
                grant_gate(stable)
                run(*action,code=1)
                grant_gate(label)
                for path in [initrd,state/'.retirement-tree',boot/'old.dtb']:
                    saved=path.read_bytes()
                    path.write_bytes(b'drift')
                    run(*action,code=1)
                    path.write_bytes(saved)
                assert initrd.exists() and tree.exists()
                assert json.loads(run(*action))==dict(preview,dry_run=False)
                assert not any(path.exists() for path in (kernel,initrd,tree))
                assert conf.read_text()==before and raw.read_bytes()==current
                assert json.loads(meta.read_text())['state']=='COMMITTED'
                assert json.loads(run('audit'))['ok']
                sys.exit(0)
            grant_gate(stable)
            gate()
            grant_gate(label)
            gate(0)
            for key,bad in [('cmdline',normal.strip()+' eaidk_ota_trial=1'),('cmdline',normal.replace(uuid,uuid[:-1]+'2')),
                            ('kernel',old),('extlinux/extlinux.conf',conf.read_text().replace('DEFAULT '+label,'DEFAULT '+stable))]:
                file=boot/key
                saved=file.read_bytes()
                file.write_text(bad)
                gate()
                file.write_bytes(saved)
            for path in [boot/'idle',root/'allow-boot-mutation']:
                path.unlink()
                gate()
                path.touch()
            with raw.open('rb') as f:
                fcntl.flock(f,fcntl.LOCK_EX)
                gate()
            final=raw.read_bytes()
            for sector in [encode(79,0,1),encode(80,1,1),bytes(512)]:
                with raw.open('r+b') as f:
                    f.seek(0x6400*512)
                    f.write(sector)
                gate()
            raw.write_bytes(final)
            gate(0)
            sys.exit(0)
        if reconcile:
            (boot/'active').touch()
            run(*health)
            def grant(label):
                run('authorize-local','--stable',label,'--candidate',release,'--bundle-sha256',sha)
            grant(stable)
            (boot/'fault').write_text('before-menu')
            run('commit',code=77)
            (boot/'fault').unlink()
            interrupted=meta.read_bytes()
            assert json.loads(interrupted)['state']=='COMMITTING' and conf.read_text()==menu and raw.read_bytes()==trial
            run('commit',code=72)
            promoted = conf.read_bytes()
            stamp = conf.stat().st_ino
            final = raw.read_bytes()
            pending = meta.read_bytes()
            assert pending==interrupted
            (boot/'active').unlink()
            (boot/'reboot').touch()
            run('commit',code=3)
            grant(stable)
            run('commit',code=3)
            grant('rockchip-kernel-'+release)
            run('commit',code=3)
            (boot/'cmdline').write_text(f'root=UUID={uuid} rootwait\n')
            raw.write_bytes(trial)
            run('commit',code=5)
            assert raw.read_bytes()==trial
            raw.write_bytes(final)
            (boot/'idle').unlink()
            run('commit',code=3)
            (boot/'idle').touch()
            for key,code in [('ping',7),('dmesg',6)]:
                (boot/key).touch()
                run('commit',code=code)
                (boot/key).unlink()
            assert meta.read_bytes()==pending and raw.read_bytes()==final
            assert 'candidate committed' in run('commit')
            done=json.loads(meta.read_text())
            assert done['state']=='COMMITTED' and done['commit_boot_id']==done['recovery_boot_id']=='normal'
            assert done['recovery_health']['remote_pass'] and done['recovery_health']['critical_pass']
            assert raw.read_bytes()==final and conf.read_bytes()==promoted and conf.stat().st_ino==stamp
            # Power loss between A81 and B82. Only the stale B80 may change.
            meta.write_bytes(pending)
            partial = bytearray(final)
            off = 0x7800*512
            partial[off:off+512] = trial[off:off+512]
            raw.write_bytes(partial)
            grant(stable)
            run('commit',code=3)
            grant('rockchip-kernel-'+release)
            (boot/'ping').touch()
            run('commit',code=7)
            (boot/'ping').unlink()
            (boot/'before-write').touch()
            run('commit',code=71)
            assert raw.read_bytes()==partial and meta.read_bytes()==pending
            (boot/'before-write').unlink()
            run('commit',code=72)
            assert raw.read_bytes()==final and meta.read_bytes()==pending
            assert 'candidate committed' in run('commit')
            assert raw.read_bytes()==final and conf.read_bytes()==promoted and conf.stat().st_ino==stamp
            # Reset after durable intent: firmware advances B80 to A81/2/1.
            fallback=bytearray(trial)
            a=0x6400*512
            fallback[a:a+512]=encode(81,2,1)
            meta.write_bytes(pending)
            raw.write_bytes(fallback)
            run('commit',code=5)
            run('rollback',code=5)
            assert raw.read_bytes()==fallback and meta.read_bytes()==pending and conf.read_bytes()==promoted
            # Only an explicit, freshly authorized and re-probed completion
            # can clear the exact firmware successor of the approved trial.
            recover='recover-commit'
            run(recover,cmd=native,code=3)
            grant(stable)
            run(recover,code=3)
            grant('rockchip-kernel-'+release)
            for key,value in [('health_epoch',1700001001),('health_boottime',-1),('health_trial','invalid')]:
                meta.write_text(json.dumps(json.loads(pending) | {key:value}))
                run(recover,code=5)
                assert raw.read_bytes()==fallback
            meta.write_bytes(pending)
            for key,code in [('ping',7),('dmesg',6)]:
                (boot/key).touch()
                run(recover,code=code)
                (boot/key).unlink()
            for wrong in (trial,partial,final):
                raw.write_bytes(wrong)
                run(recover,code=5)
                assert raw.read_bytes()==wrong
            raw.write_bytes(fallback)
            (boot/'cmdline').write_text(f'root=UUID={uuid} rootwait debug')
            run(recover,code=3)
            (boot/'cmdline').write_text(f'root=UUID={uuid} rootwait\n')
            assert meta.read_bytes()==pending and raw.read_bytes()==fallback
            (boot/'before-write').touch()
            run(recover,code=71)
            (boot/'before-write').unlink()
            assert meta.read_bytes()==pending and raw.read_bytes()==fallback
            first=bytearray(fallback)
            first[off:off+512]=encode(82,0,0)
            complete=bytearray(first)
            complete[a:a+512]=encode(83,0,0)
            run(recover,code=72)
            assert raw.read_bytes()==complete and meta.read_bytes()==pending
            raw.write_bytes(first)
            run(recover,code=72)
            assert raw.read_bytes()==complete and meta.read_bytes()==pending
            run(recover)
            done=json.loads(meta.read_text())
            assert done['state']=='COMMITTED' and done['recovery_route']=='promoted-altboot'
            events=[json.loads(p.read_text()) for p in (state/'history').glob('*.json')]
            recovered,=[e for e in events if e.get('operation')=='recover-commit']
            assert recovered['checkpoint']==2 and recovered['route']=='promoted-altboot'
            assert recovered['trial_boot_id']=='next' and recovered['commit_boot_id']=='normal'
            assert done['recovery_health']['remote_pass'] and done['recovery_health']['critical_pass']
            assert conf.read_bytes()==promoted and conf.stat().st_ino==stamp and raw.read_bytes()==complete
            run(recover,code=5)
            meta.write_bytes(pending)
            raw.write_bytes(fallback)
            # If rename never happened, the original default actually booted.
            conf.write_text(menu)
            (boot/'kernel').write_text(old)
            run('rollback',code=3)
            grant(stable)
            run('commit',code=5)
            (boot/'cmdline').write_text(f'root=UUID={uuid} rootwait debug')
            run('rollback',code=3)
            (boot/'cmdline').write_text(f'root=UUID={uuid} rootwait\n')
            assert meta.read_bytes()==pending and raw.read_bytes()==fallback
            for key in ('files','after_sha256','before'):
                bad=json.loads(pending)
                bad['commit_intent'][key]+='x'
                meta.write_text(json.dumps(bad))
                run('rollback',code=5)
                assert raw.read_bytes()==fallback and conf.read_text()==menu
            meta.write_bytes(pending)
            (boot/'before-write').touch()
            run('rollback',code=71)
            (boot/'before-write').unlink()
            resumed=json.loads(meta.read_text())
            assert resumed['state']=='ROLLBACK_PENDING' and 'commit_intent' not in resumed
            assert resumed['rollback_intent']['kind']=='fallback' and raw.read_bytes()==fallback
            run('rollback',code=72)
            run('rollback')
            fallback[a:a+512]=encode(83,0,0)
            fallback[off:off+512]=encode(82,0,0)
            assert raw.read_bytes()==fallback and conf.read_text()==menu and conf.stat().st_ino==stamp
            assert json.loads(meta.read_text())['state']=='ROLLED_BACK'
            conf.write_bytes(promoted)
            (boot/'kernel').write_text(release)
            # Same trial, exactly at expiry, promoted but neither copy cleared.
            meta.write_bytes(pending)
            raw.write_bytes(trial)
            (boot/'reboot').unlink()
            (boot/'cmdline').write_text(json.loads(initial)['candidate_identity']['parsed']['append'])
            grant(stable)
            (boot/'expired').touch()
            run('commit',code=3)
            grant(stable)
            run('commit',code=3)
            (boot/'active').touch()
            (boot/'ping').touch()
            run('commit',code=7)
            (boot/'ping').unlink()
            (boot/'before-write').touch()
            run('commit',code=71)
            (boot/'before-write').unlink()
            (boot/'dmesg').touch()
            run('commit',code=6)
            (boot/'dmesg').unlink()
            assert meta.read_bytes()==pending and raw.read_bytes()==trial
            (boot/'after-write').unlink()
            assert 'candidate committed' in run('commit')
            assert json.loads(meta.read_text())['recovery_boot_id']=='next'
            assert raw.read_bytes()==final and conf.read_bytes()==promoted and conf.stat().st_ino==stamp
            sys.exit(0)
        run(*health, cmd=native, code=3)
        run(*health, code=5)
        (boot/'active').touch()
        (boot/'stop').touch()
        run(*health, code=5)
        (boot/'stop').unlink()
        (boot/'active').touch()
        for key, code in [('ping', 7), ('dmesg', 6)]:
            (boot/key).touch()
            report = json.loads(run(*health, code=code))
            assert report['critical_pass'] == (code == 7) and report['remote_pass'] == (code == 6)
            (boot/key).unlink()
        assert initial == meta.read_bytes()
        fault = boot/'fault'
        for mode in ('space', 'write'):
            fault.write_text(mode)
            assert not run(*health, code=1) and initial == meta.read_bytes()
        fault.unlink()
        assert json.loads(run(*health))['remote_pass']
        verdict = json.loads(meta.read_text())
        assert verdict['state'] == 'HEALTHY' and verdict['health_boot_id'] == 'next'
        assert verdict['previous_state'] == 'ARMING'
        sample = root/'fresh.json'
        for patch in ({}, {'state':'ARMED'}, {'health_epoch':None}, {'health_boottime':-1},
                      {'health_epoch':1700000000.0}, {'health_epoch':2**64-1},
                      {'health_trial':'other'}, {'candidate_identity':{}}):
            sample.write_text(json.dumps(verdict | patch))
            got = subprocess.check_output([*test,'fresh',sample], text=True, timeout=10)
            assert got == ('0000000' if patch else '1100000'), (patch, got)
        (boot/'ping').touch()
        run(*health, code=7)
        revoked = json.loads(meta.read_text())
        assert revoked['state'] == 'ARMED' and 'health_boot_id' not in revoked
        assert not any(key.startswith('health_') for key in revoked)
        (boot/'ping').unlink()
        assert 'REMOTE_HEALTH=PASS' in run('health')
        assert json.loads(meta.read_text())['previous_state'] == 'ARMED'
        for mode, code in [('sync', 1), ('crash', 73)]:
            fault.write_text(mode)
            assert not run(*health, code=code)
            assert (state/'.metadata-intent').exists() and json.loads(meta.read_text())['state'] == 'ARMED'
            fault.unlink()
            assert json.loads(run(*health))['critical_pass']
            assert not (state/'.metadata-intent').exists() and json.loads(meta.read_text())['state'] == 'HEALTHY'
        assert raw.read_bytes() == trial and conf.read_text() == menu
        saved = root/'before'
        saved.write_text(menu)
        snapshot = meta.read_bytes()

        def review(mode='retry', ok=True):
            before = conf.read_bytes()
            p = subprocess.run([*test,'promotion',state,boot,modules,saved,mode],capture_output=True,timeout=30)
            assert p.returncode == (0 if ok else 1), (p.stdout,p.stderr)
            assert conf.read_bytes() == before and meta.read_bytes() == snapshot
            if ok:
                return json.loads(p.stdout)

        verified = review('initial')
        assert review() == verified
        conf.write_text(verified['after'])
        review('initial',False)
        assert review() == verified
        for target in (rescue_dir/'Image', modules/old/'a.ko', boot/'old.dtb', modules/release/'modules.dep'):
            contents = target.read_bytes()
            target.unlink()
            review(ok=False)
            target.write_bytes(contents)
        (boot/'old.dtb').write_bytes(b'changed')
        assert review()['digest'] != verified['digest']
        (boot/'old.dtb').write_bytes(b'fixture')
        conf.write_text(verified['after']+'# drift\n')
        review(ok=False)
        conf.write_text(menu)
        assert review() == verified and raw.read_bytes() == trial
        run('commit',cmd=native,code=3)
        run('commit',code=3)  # authorization belongs to pre-trial boot
        run('authorize-local','--stable',stable,'--candidate',release,'--bundle-sha256',sha)
        (boot/'active').unlink()
        run('commit',code=3)
        assert meta.read_bytes() == snapshot and conf.read_text() == menu
        (boot/'active').touch()
        for mode in ('space','write'):
            fault.write_text(mode)
            assert not run('commit',code=1)
            assert meta.read_bytes() == snapshot and conf.read_text() == menu and raw.read_bytes() == trial
        fault.write_text('crash')
        run('commit',code=73)
        assert (state/'.metadata-intent').exists() and meta.read_bytes() == snapshot
        assert conf.read_text() == menu and raw.read_bytes() == trial
        fault.unlink()
        (boot/'before-write').touch()
        run('commit',code=71)
        assert conf.read_text() == verified['after'] and raw.read_bytes() == trial
        pending = json.loads(meta.read_bytes())
        assert pending['state'] == 'COMMITTING' and pending['commit_intent']['before'] == menu
        (boot/'before-write').unlink()
        (root/'allow-boot-mutation').unlink()
        run('commit',code=3)
        (root/'allow-boot-mutation').touch()
        (boot/'old.dtb').write_bytes(b'drift')
        run('commit',code=5)
        assert raw.read_bytes() == trial
        (boot/'old.dtb').write_bytes(b'fixture')
        with raw.open('r+b') as disk:
            disk.seek(0x6400*512)
            disk.write(encode(81,0,0))
        run('commit',code=72)
        final = bytearray(trial)
        for sector, seq in [(0x6400,81),(0x7800,82)]:
            final[sector*512:(sector+1)*512] = encode(seq,0,0)
        assert raw.read_bytes() == final and json.loads(meta.read_bytes()) == pending
        (boot/'active').unlink()
        assert 'candidate committed' in run('commit')
        done = json.loads(meta.read_text())
        assert done['state'] == 'COMMITTED' and done['previous_release'] == old
        assert done['commit_boot_id'] == 'next' and 'commit_intent' not in done
        assert done['promoted_default'] == 'rockchip-kernel-'+release
        run('commit',code=5)
        assert raw.read_bytes() == final and conf.read_text() == verified['after']
        # Restore the isolated HEALTHY fixture and run a clean two-write commit.
        (boot/'after-write').unlink()
        (boot/'active').touch()
        meta.write_bytes(snapshot)
        raw.write_bytes(trial)
        conf.write_text(menu)
        history = set((state/'history').iterdir())
        assert 'candidate committed' in run('commit')
        events = [json.loads(f.read_text()) for f in set((state/'history').iterdir())-history]
        assert sorted((e['from'], e['to']) for e in events) == [('COMMITTING','COMMITTED'),('HEALTHY','COMMITTING')]
        assert raw.read_bytes() == final and conf.read_text() == verified['after']
        sys.exit(0)

    def contract(ok, running=uuid):
        before = meta.read_bytes(), raw.read_bytes(), sorted((state/'history').iterdir())
        p = subprocess.run([*test, 'contract', state, boot, modules, running], capture_output=True, timeout=240)
        assert p.returncode == (0 if ok else 3), (p.stdout, p.stderr)
        assert before == (meta.read_bytes(), raw.read_bytes(), sorted((state/'history').iterdir()))
        if ok:
            assert json.loads(p.stdout) == entry
        else:
            assert not p.stdout

    contract(False)
    if retry_install:
        fault = boot/'install-fault'
        before = meta.read_bytes()
        fault.write_text('limited')
        run(install, code=1)
        assert not (modules/release).exists()
        fault.write_text('modules-published')
        run(install, code=78)
        index = modules/release/'modules.dep'
        inode = index.stat().st_ino
        for mode in ('limited-bytes', 'limited-inodes'):
            fault.write_text(mode)
            run(install, code=1)
        assert meta.read_bytes() == before and raw.read_bytes() == original and conf.read_text() == menu
        fault.write_text('limited')
        plan = json.loads(run('--json', 'plan-install', release, cmd=native))
        assert plan['required_rootfs_bytes'] == 4 << 20 and plan['required_module_inodes'] == 4
        saved = index.read_bytes()
        index.write_bytes(saved+b'!')
        run('--json', 'plan-install', release, cmd=native, code=1)
        run(install, code=1)
        assert meta.read_bytes() == before and index.read_bytes() == saved+b'!'
        index.write_bytes(saved)
        run(install)
        assert index.stat().st_ino == inode and raw.read_bytes() == original and conf.read_text() == menu
        fault.unlink()
        entry = json.loads(meta.read_text())['candidate_identity']
        contract(True)
        sys.exit(0)
    for cmd in (install, install, install+'-hang-test'):
        out = run(cmd)
        data = json.loads(meta.read_text())
        assert data['state'] == 'STAGED' and len(data['installed']) == 5
        entry = data['candidate_identity']
        text = Path(entry['conf']).read_text()
        assert digest(text.encode()) == entry['conf_sha256'] and uuid in text
        assert ('eaidk_ota_hang_test=1' in text) == (cmd != install)
        assert all(f'  {k}  {v[:16]}…' in out for k, v in data['installed'].items())
        assert (modules/release/'modules.dep').is_file() and conf.read_text() == menu
        assert raw.read_bytes() == original
        contract(True)
    if 'EAIDK_INSTALL_FIXTURE' not in os.environ:
        contract(False, uuid[:-1]+'2')
        candidate = Path(entry['conf'])
        for path in [candidate, modules/release/'modules.dep', modules/release/'.eaidk-ota-installed',
                     *(boot/entry['parsed'][k].lstrip('/') for k in ('linux', 'initrd', 'fdt'))]:
            saved = path.read_bytes()
            path.unlink()
            contract(False)
            assert not path.exists()
            bad = bytes([saved[0] ^ 1])+saved[1:] if saved else b'!'
            path.write_bytes(bad)
            contract(False)
            assert path.read_bytes() == bad
            path.write_bytes(saved)
        conf.write_text(menu.replace('rootwait', 'rootwait quiet'))
        contract(False)
        conf.write_text(menu)
        for key in ('marker', 'stable_default', 'bundle_sha256', 'conf_sha256'):
            changed = json.loads(json.dumps(data))
            changed['candidate_identity'][key] += 'x'
            meta.write_text(json.dumps(changed))
            contract(False)
        changed = json.loads(json.dumps(data))
        changed['installed'][str(boot/('Image-'+release))] += 'x'
        meta.write_text(json.dumps(changed))
        contract(False)
        meta.write_text(json.dumps(data))
        contract(True)
    if 'EAIDK_INSTALL_FIXTURE' not in os.environ:
        run('try', code=3)
        (boot/'idle').touch()
        run('arm', cmd=native, code=3)
        candidate.unlink()
        run('arm', code=3)
        candidate.write_text(text)
        flag = root/'allow-boot-mutation'
        flag.unlink()
        run('arm', code=3)
        flag.touch()
        assert raw.read_bytes() == original and json.loads(meta.read_text())['state'] == 'STAGED'
        (boot/'before-write').touch()
        run('arm', code=71)
        (boot/'before-write').unlink()
        assert raw.read_bytes() == original and json.loads(meta.read_text())['state'] == 'ARMING'
        run(install, code=5)
        (boot/'after-write').touch()
        run('try', code=72)
        (boot/'after-write').unlink()
        armed = raw.read_bytes()
        offset = 0x6400*512
        assert armed[:offset] == original[:offset] and armed[offset+512:] == original[offset+512:]
        assert int.from_bytes(armed[offset+12:offset+16], 'little') == 79
        assert json.loads(meta.read_text())['state'] == 'ARMING'
        intent = meta.read_bytes()
        stale = json.loads(intent)
        stale['arm_after'] = '0'*64
        meta.write_text(json.dumps(stale))
        run('try', code=5)
        assert raw.read_bytes() == armed
        meta.write_bytes(intent)
        flag.unlink()
        run('try', code=3)
        flag.touch()
        assert 'candidate armed' in run('arm')
        saved = meta.read_bytes()
        assert json.loads(saved)['state'] == 'ARMED'
        assert 'already armed' in run('try')
        assert raw.read_bytes() == armed and meta.read_bytes() == saved
        raw.write_bytes(original)
        run('arm', code=5)
        assert raw.read_bytes() == original
        meta.write_text(json.dumps(data))
    (modules/release/'modules.dep').unlink()
    before = meta.read_bytes()
    run(install, code=1)
    assert meta.read_bytes() == before and Path(entry['conf']).read_text() == text
