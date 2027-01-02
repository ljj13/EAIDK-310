"""Same-release evidence with isolated files and optional link-time simulated console."""
import fcntl
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
from payload import fixture, digest, release, image, ram, dtb, mod

legacy = runpy.run_path(str(Path(__file__).resolve().parents[2]/'tests/reference/legacy-ota/eaidk-ota'))
real = os.environ.get('EAIDK_KNOWN_GOOD_FIXTURE')
uuid = '10000000-0000-4000-8000-000000000001'
append = 'root=UUID='+uuid+' rootwait console=ttyS2,1500000n8'
label = 'rockchip-kernel-'+release
with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    scratch = base/'scratch'
    scratch.mkdir(mode=0o700)
    file = base/'bundle.tar.zst'
    if real:
        shutil.copyfile(real, file)
        pin = 'fa55a65bc64d16ca6e60539ed51d5a22fef71efb530c69195cd4ffde4ae988dc'
    else:
        fixture(base).replace(file)
        pin = digest(file.read_bytes())
    assert digest(file.read_bytes()) == pin
    subprocess.run(['tar', '--zstd', '-xf', file, '--strip-components=1', '-C', base], check=True)
    boot = base/'boot'
    (base/'root/lib/modules').rename(base/'modules')
    modules = base/'modules'/release
    (modules/'.eaidk-ota-installed').write_text(f'release={release}\nbundle={pin}\n')
    (boot/'extlinux').mkdir()
    stable = boot/'extlinux/extlinux.conf'
    stable.write_text(f'default {label}\nlabel {label}\n LINUX {image[4:]}\n INITRD {ram[4:]}\n'
                      f' FDT {dtb[4:]}\n APPEND {append}\n')
    identity = legacy['install_candidate_conf'](boot, release, pin, Path(dtb).name, False)
    trial = boot/'extlinux/extlinux-candidate.conf'
    record = {str(p): digest(p.read_bytes()) for p in (base/image, base/ram, base/dtb, trial)}
    record[str(modules)] = digest((modules/'modules.dep').read_bytes())+f' ({2749 if real else 1} modules)'
    state = dict(state='COMMITTED', release=release, bundle_sha256=pin, installed=record)

    def invoke(code, **changes):
        plan = dict(state=state, pin=pin, uuid=uuid, append=append)
        plan.update(changes)
        (boot/'plan').write_text(json.dumps(plan))

        def snapshot():
            return {p: (p.stat().st_ino, p.stat().st_mtime_ns, digest(p.read_bytes()))
                    for root in (boot, modules) for p in root.rglob('*') if p.is_file()}

        before = snapshot()
        proc = subprocess.run([*sys.argv[1:], boot, 'files'], capture_output=True, timeout=300)
        assert proc.returncode == code, proc
        if not code:
            assert json.loads(proc.stdout) == identity
        assert before == snapshot() and not list(scratch.iterdir())

    reject=sys.argv[1].startswith('--reject-')
    recovery=reject or sys.argv[1] in ('--elapsed','--later')
    if recovery or sys.argv[1] in ('--cli','--preview','--prepare','--cancel','--arm','--arm-direct','--health','--commit'):
        test = sys.argv[2:]
        raw = boot/'raw'
        subprocess.run([*test,'image',raw],check=True)
        (boot/'cmdline').write_text(append+'\n')
        (boot/'kernel').write_text(release)
        (boot/'idle').touch()
        flag = base/'allow-boot-mutation'
        flag.touch()
        folder = base/'state'
        folder.mkdir()
        meta = folder/'state.json'
        state.update(commit_boot_id='old',promoted_default=label,
                     candidate_identity=dict(identity,stable_default='obsolete'))
        meta.write_text(json.dumps(state))
        encode = runpy.run_path(str(Path(__file__).resolve().parents[2]/'tests/reference/legacy-ota/eaidk-bootstate'))['raw_encode']
        def authorize(stable_label):
            subprocess.run([*test,'--state-dir',folder,'--boot-dir',boot,'--run-dir',base/'run',
                            '--config-dir',base,'authorize-local','--candidate',release,'--bundle-sha256',pin,
                            '--stable',stable_label],check=True)
        def preview(code=1, value=pin):
            def snapshot():
                return [digest(p.read_bytes()) for p in (meta,raw,stable,trial)]
            before = snapshot()
            proc = subprocess.run([*test,'known-preview',base,value],capture_output=True,timeout=300)
            assert proc.returncode==code,proc
            assert before==snapshot() and not list(scratch.iterdir()) and not list((folder/'history').iterdir())
            if not code:
                result=json.loads(proc.stdout)
                assert result['candidate_identity']==identity and result['arm_boot_id']=='next'
                assert result['arm_before']==digest(encode(77,0,0)+encode(78,0,0))
                assert result['arm_after']==digest(encode(79,0,1)+encode(78,0,0))
                assert result['arm_successors']['trial']==digest(encode(79,0,1)+encode(80,1,1))
        if sys.argv[1]=='--cli':
            authorize(label)
            preview()  # no independent recovery entry
        rescue='6.12.108-eaidk310-zramfix1'
        directory=boot/'rescue'/rescue
        directory.mkdir(parents=True)
        for item in ('Image','uInitrd','board.dtb'):
            (directory/item).write_bytes(b'fixture')
        tree=base/'modules'/rescue
        tree.mkdir()
        (tree/'a.ko').write_bytes(b'module')
        (tree/'modules.dep').write_text('a.ko:\n')
        stable.write_text(stable.read_text()+f'label rescue\n LINUX /rescue/{rescue}/Image\n'
                          f' INITRD /rescue/{rescue}/uInitrd\n FDT /rescue/{rescue}/board.dtb\n APPEND {append}\n')
        if sys.argv[1]=='--cli':
            file.rename(folder/('known-good-'+pin+'.tar.zst'))
            prefix=[*test,'--state-dir',folder,'--boot-dir',boot,'--modules-dir',base/'modules',
                    '--config-dir',base,'--run-dir',base/'run','--json']
            def cli(action,code=0,extra=()):
                p=subprocess.run([*prefix,'--backend','raw',*extra,'known-good',action,'--bundle-sha256',pin],
                                 capture_output=True,timeout=300)
                assert p.returncode==code,p
                if p.stdout and not code:
                    return json.loads(p.stdout)
            menus=[stable.read_bytes(),trial.read_bytes()]
            original=raw.read_bytes()
            authorize(label)
            for key in ('--raw-device','--watchdog-dev','--trial-feed-unit','--trial-feed-bin','--bootstate-tool'):
                cli('prepare',3,(key,'invalid'))
            assert cli('preview')['state']=='PREVIEW'
            assert cli('prepare')['state']=='ARMING'
            saved=meta.read_bytes()
            tree.chmod(0o777)
            denied=subprocess.run([*prefix,'--backend','raw','known-good','arm','--bundle-sha256',pin],
                                  capture_output=True,timeout=300)
            assert denied.returncode==1 and b'untrusted recovery module path' in denied.stderr,denied
            assert raw.read_bytes()==original and meta.read_bytes()==saved
            cli('cancel-unarmed')
            tree.chmod(0o755)
            assert raw.read_bytes()==original and json.loads(meta.read_text())['state']=='COMMITTED'
            cli('prepare')
            assert cli('arm')['state']=='ARMED'
            cli('rollback')
            assert json.loads(meta.read_text())['state']=='COMMITTED'
            assert raw.read_bytes()==original.replace(encode(77,0,0),encode(81,0,0)).replace(encode(78,0,0),encode(80,0,0))
            cli('prepare')
            cli('arm')
            counted=original.replace(encode(77,0,0),encode(83,1,1)).replace(encode(78,0,0),encode(82,0,1))
            assert raw.read_bytes()==counted.replace(encode(83,1,1),encode(81,0,0))
            raw.write_bytes(counted)
            (boot/'reboot').touch()
            (boot/'idle').unlink()
            (boot/'active').touch()
            (boot/'cmdline').write_text(identity['parsed']['append']+'\n')
            assert cli('health')['critical_pass']
            cli('commit',3)
            authorize(label)
            cli('commit')
            assert raw.read_bytes()==original.replace(encode(77,0,0),encode(85,0,0)).replace(encode(78,0,0),encode(84,0,0))
            assert json.loads(meta.read_text())['commit_boot_id']=='normal'
            assert [stable.read_bytes(),trial.read_bytes()]==menus
            sys.exit(0)
        if sys.argv[1]!='--preview':
            fixed = [digest(p.read_bytes()) for p in (raw,stable,trial)]
            def prepare(code,command='known-prepare'):
                p=subprocess.run([*test,command,base,pin],capture_output=True,timeout=300)
                assert p.returncode==code,p
                assert [digest(path.read_bytes()) for path in (raw,stable,trial)]==fixed
                assert not list(scratch.iterdir())
                if not code:
                    return json.loads(p.stdout)
            if recovery or sys.argv[1] in ('--arm','--arm-direct','--health','--commit'):
                def arm(code):
                    return prepare(code,'known-arm')
                authorize(label)
                arm(1)
                prepare(0)
                saved=meta.read_bytes()
                original=raw.read_bytes()
                assert original.count(encode(77,0,0))==1
                armed=original.replace(encode(77,0,0),encode(79,0,1))
                if recovery or sys.argv[1] in ('--health','--commit'):
                    fixed[0]=digest(armed)
                    assert arm(0)['state']=='ARMED'
                    if reject:
                        kind=sys.argv[1].removeprefix('--reject-')
                        def rollback(code):
                            p=subprocess.run([*test,'known-rollback',base,pin],capture_output=True,timeout=300)
                            assert p.returncode==code,p
                            assert [digest(path.read_bytes()) for path in (raw,stable,trial)]==fixed
                            assert not list(scratch.iterdir())
                        a,b,fa,fb={
                            'cancel':((79,0,1),(78,0,0),81,80),
                            'trial':((79,0,1),(80,1,1),81,82),
                            'fallback':((81,2,1),(80,1,1),83,82)}[kind]
                        start=original.replace(encode(77,0,0),encode(*a)).replace(encode(78,0,0),encode(*b))
                        raw.write_bytes(start)
                        fixed[0]=digest(start)
                        if kind!='cancel':
                            (boot/'reboot').touch()
                            rollback(3)
                        authorize(label)
                        if kind=='trial':
                            (boot/'idle').unlink()
                            (boot/'active').touch()
                        if not real:
                            (boot/'cmdline').write_text(append if kind=='trial' else identity['parsed']['append'])
                            rollback(3)
                        (boot/'cmdline').write_text(identity['parsed']['append'] if kind=='trial' else append)
                        if not real:
                            (boot/'before-write').touch()
                            rollback(71)
                            (boot/'before-write').unlink()
                            assert json.loads(meta.read_text())['state']=='ROLLBACK_PENDING'
                            authorize('obsolete')
                            rollback(3)
                            authorize(label)
                        fixed[0]=digest(start.replace(encode(*a),encode(fa,0,0)).replace(encode(*b),encode(fb,0,0)))
                        if not real:
                            (boot/'after-write').touch()
                            rollback(72)
                            (boot/'before-write').touch()
                        rollback(0)
                        result=json.loads(meta.read_text())
                        assert result.pop('previous_state')=='ROLLBACK_PENDING' and result.pop('updated')
                        assert result.pop('bootstate') and result==state
                        events=[json.loads(p.read_text()) for p in (folder/'history').iterdir()]
                        event,=[e for e in events if e.get('operation')=='known-good-rollback']
                        assert event['route']==kind
                        rollback(5)
                        sys.exit(0)
                    def health(code):
                        return prepare(code,'known-health')
                    (boot/'reboot').touch()
                    (boot/'idle').unlink()
                    (boot/'active').touch()
                    counted=armed.replace(encode(78,0,0),encode(80,1,1))
                    raw.write_bytes(counted)
                    fixed[0]=digest(counted)
                    if not real:
                        health(5)  # Same uname without marker.
                        saved=meta.read_bytes()
                        meta.write_text(json.dumps(json.loads(saved)|{'baseline_sha256':'bad'}))
                        health(5)
                        meta.write_bytes(saved)
                    (boot/'cmdline').write_text(identity['parsed']['append']+'\n')
                    if not real:
                        for name,code in [('dmesg',6),('ping',7),('stop',5)]:
                            (boot/name).touch()
                            health(code)
                            (boot/name).unlink()
                            assert meta.read_bytes()==saved
                        (boot/'active').touch()
                    report=health(0)
                    assert report['critical_pass'] and report['remote_pass']
                    result=json.loads(meta.read_bytes())
                    assert result['state']=='HEALTHY' and result['health_boot_id']=='normal'
                    assert result['health_trial']==result['arm_successors']['trial']
                    assert result['committed_baseline']==state
                    if recovery or sys.argv[1]=='--commit':
                        def commit(code):
                            p=subprocess.run([*test,'known-commit',base,pin],capture_output=True,timeout=300)
                            assert p.returncode==code,p
                            assert [digest(path.read_bytes()) for path in (raw,stable,trial)]==fixed
                            assert not list(scratch.iterdir())
                        commit(3)  # The previous boot's token is not valid here.
                        authorize('obsolete')
                        commit(3)
                        authorize(label)
                        if recovery:
                            later=sys.argv[1]=='--later'
                            (boot/'before-write').touch()
                            commit(71)
                            (boot/'before-write').unlink()
                            intent=meta.read_bytes()
                            (boot/sys.argv[1][2:]).touch()
                            commit(3)
                            authorize(label)
                            if later:
                                (boot/'active').unlink()
                                (boot/'cmdline').write_text(append+'\n')
                                (boot/'idle').touch()
                                commit(5)  # No committed authority yet.
                                partial=counted.replace(encode(79,0,1),encode(81,0,0))
                                raw.write_bytes(partial)
                                fixed[0]=digest(partial)
                                (boot/'idle').unlink()
                                commit(5)
                                (boot/'idle').touch()
                            (boot/'ping').touch()
                            commit(7)
                            (boot/'ping').unlink()
                            assert meta.read_bytes()==intent
                            cleared=counted.replace(encode(79,0,1),encode(81,0,0)).replace(encode(80,1,1),encode(82,0,0))
                            fixed[0]=digest(cleared)
                            commit(0)
                            result=json.loads(meta.read_bytes())
                            assert result['state']=='COMMITTED' and result['commit_boot_id']==('later' if later else 'normal')
                            events=[json.loads(p.read_text()) for p in (folder/'history').iterdir()]
                            event,=[e for e in events if e.get('operation')=='known-good-commit']
                            assert event['trial_boot_id']=='normal' and event['recovery']['normal']==later
                            assert event['recovery']['health']['remote_pass'] is True
                            sys.exit(0)
                        if not real:
                            (boot/'active').unlink()
                            commit(5)
                            (boot/'active').touch()
                            assert json.loads(meta.read_bytes())==result
                            (boot/'before-write').touch()
                            commit(71)
                            (boot/'before-write').unlink()
                            assert json.loads(meta.read_bytes())['state']=='COMMITTING'
                            partial=counted.replace(encode(79,0,1),encode(81,0,0))
                            raw.write_bytes(partial)
                            fixed[0]=digest(partial)
                            authorize('obsolete')
                            commit(3)
                            authorize(label)
                        cleared=counted.replace(encode(79,0,1),encode(81,0,0)).replace(encode(80,1,1),encode(82,0,0))
                        fixed[0]=digest(cleared)
                        if not real:
                            (boot/'after-write').touch()
                            commit(72)
                            (boot/'before-write').touch()
                            (boot/'active').unlink()
                            assert json.loads(meta.read_bytes())['state']=='COMMITTING'
                        commit(0)
                        result=json.loads(meta.read_bytes())
                        assert result['state']=='COMMITTED' and result['commit_boot_id']=='normal'
                        assert result['candidate_identity']==identity and result['installed']==record
                        assert result['promoted_default']==label and 'known_trial' not in result
                        commit(5)
                        sys.exit(0)
                    if not real:
                        (boot/'active').unlink()
                        health(5)
                        result=json.loads(meta.read_bytes())
                        assert result['state']=='ARMED' and not any(k.startswith('health_') for k in result)
                    sys.exit(0)
                if sys.argv[1]=='--arm-direct':
                    fixed[0]=digest(armed)
                    assert arm(0)['state']=='ARMED'
                    arm(1)
                    events=[json.loads(p.read_text()) for p in (folder/'history').iterdir()]
                    assert len(events)==2 and any(e['operation']=='known-good-arm' and not e['recovered'] for e in events)
                    sys.exit(0)
                if not real:
                    for name in ('expired','before-write'):
                        marker=boot/name
                        marker.touch()
                        arm(71 if name=='before-write' else 1)
                        marker.unlink()
                        assert meta.read_bytes()==saved
                    meta.write_text(json.dumps(json.loads(saved)|{'arm_after':'changed'}))
                    arm(1)
                    meta.write_bytes(saved)
                (boot/'after-write').touch()
                fixed[0]=digest(armed)
                arm(72)
                assert meta.read_bytes()==saved
                (boot/'after-write').unlink()
                (boot/'before-write').touch()  # Acknowledgement must never write again.
                prepare(1,'known-cancel')
                (boot/'expired').touch()
                arm(1)
                (boot/'expired').unlink()
                assert meta.read_bytes()==saved
                result=arm(0)
                assert result['state']=='ARMED' and result['previous_state']=='ARMING'
                assert result['arm_after']==digest(encode(79,0,1)+encode(78,0,0))
                arm(1)
                events=[json.loads(p.read_text()) for p in (folder/'history').iterdir()]
                assert len(events)==2 and any(e['operation']=='known-good-arm' and e['recovered'] for e in events)
                sys.exit(0)
            if sys.argv[1]=='--cancel':
                def cancel(code):
                    return prepare(code,'known-cancel')
                authorize(label)
                cancel(1)
                prepare(0)
                pending=meta.read_bytes()
                original=raw.read_bytes()
                assert original.count(encode(77,0,0))==1
                for replacement in (encode(79,0,1),encode(79,0,0)):
                    raw.write_bytes(original.replace(encode(77,0,0),replacement))
                    fixed[0]=digest(raw.read_bytes())
                    cancel(1)
                    assert meta.read_bytes()==pending
                raw.write_bytes(original)
                fixed[0]=digest(original)
                (boot/'reboot').touch()
                cancel(1)
                authorize(label)
                prepare(1)
                assert meta.read_bytes()==pending
                restored=cancel(0)
                assert restored==json.loads(meta.read_bytes())
                assert restored==state|{'previous_state':'ARMING','updated':restored['updated']}
                cancel(1)
                events=[json.loads(p.read_text()) for p in (folder/'history').iterdir()]
                assert len(events)==2
                event,=[e for e in events if e['operation']=='known-good-cancel-unarmed']
                assert (event['prepared_on'],event['cancelled_on'])==('next','normal')
                if not real:
                    prepare(0)
                    fault=boot/'rollback-fault'
                    fault.write_text('crash')
                    cancel(73)
                    fault.unlink()
                    assert (folder/'.metadata-intent').is_file()
                    cancel(1)  # Store finishes the journal, never creates a second cancellation.
                    assert not (folder/'.metadata-intent').exists()
                    assert json.loads(meta.read_text())['state']=='COMMITTED'
                    assert len(list((folder/'history').iterdir()))==4
                sys.exit(0)
            prepare(1)
            authorize(label)
            fault=boot/'rollback-fault'
            fault.write_text('crash')
            prepare(73)
            fault.unlink()
            assert (folder/'.metadata-intent').is_file() and json.loads(meta.read_text())==state
            # Metadata recovery is not a grant to continue after authorization expires.
            (boot/'expired').touch()
            prepare(1)
            (boot/'expired').unlink()
            saved=meta.read_bytes()
            data=json.loads(saved)
            assert data['state']=='ARMING' and data['known_good'] is True and data['committed_baseline']==state
            assert data['candidate_identity']==data['arm_candidate']==identity
            assert data['stable_menu_sha256']==digest(stable.read_bytes())
            assert not (folder/'.metadata-intent').exists()
            assert prepare(0)=={k:v for k,v in data.items() if k not in ('updated','previous_state')}
            assert meta.read_bytes()==saved
            if not real:
                for key in ('arm_before','arm_after','arm_successors','arm_boot_id','stable_menu_sha256','arm_candidate'):
                    meta.write_text(json.dumps(data|{key:'changed'}))
                    prepare(1)
                meta.write_text(json.dumps(data|{'committed_baseline':state|{'previous_release':'changed'}}))
                prepare(1)
                meta.write_bytes(saved)
                stable.write_text(stable.read_text()+'\n')
                fixed[1]=digest(stable.read_bytes())
                prepare(1)
            events=list((folder/'history').iterdir())
            assert len(events)==1 and json.loads(events[0].read_text())['operation']=='known-good-prepare'
            sys.exit(0)
        preview()
        authorize('obsolete')
        preview()
        authorize(label)
        preview(0)
        if not real:
            preview(value='0'*64)
            for p in (raw,folder/'locks/eaidk-ota.lock'):
                with p.open() as locked:
                    fcntl.flock(locked,fcntl.LOCK_EX)
                    preview()
            for p in (flag,boot/'idle'):
                p.unlink(); preview(); p.touch()
            for p in (boot/'expired',boot/'same-boot'):
                p.touch(); preview(); p.unlink()
            for p,data in [(boot/'cmdline',append+' debug'),(boot/'kernel','other'),
                           (meta,json.dumps(dict(state,commit_boot_id='next'))),
                           (meta,json.dumps(dict(state,state='ARMING'))),
                           (meta,json.dumps(dict(state,known_good=True)))]:
                old=p.read_text(); p.write_text(data); preview(); p.write_text(old)
            with raw.open('r+b') as f:
                f.seek(0x6400*512); f.write(encode(79,0,1)); f.flush(); preview()
                f.seek(0x6400*512); f.write(encode(77,0,0))
            preview(0)
        sys.exit(0)
    invoke(0)
    if not real:
        invoke(1, state=dict(state, state='STAGED'))
        invoke(1, pin='0'*64)
        invoke(1, pin='0'*64, state=dict(state, bundle_sha256='0'*64))
        invoke(1, append=append+' debug')
        invoke(1, uuid=uuid[:-1]+'2')
        for key in record:
            invoke(1, state=dict(state, installed={**record, key: '0'*64}))
        for p in (base/image, base/ram, base/dtb, modules/'kernel'/Path(mod).name,
                  modules/'.eaidk-ota-installed', trial):
            original = p.read_bytes()
            p.write_bytes(original+b'x')
            invoke(1)
            p.write_bytes(original)
        invoke(0)
