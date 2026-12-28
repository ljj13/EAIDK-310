"""Offline checks for the installed (not staged) kernel graph."""
import json
import os
from pathlib import Path
import runpy
import tempfile
import unittest
from types import SimpleNamespace

if os.name != 'nt':
    ota = SimpleNamespace(**runpy.run_path(str(Path(__file__).resolve().parents[1] / 'eaidk-ota')))


@unittest.skipIf(os.name == 'nt', 'run in Linux with real POSIX paths')
class Inventory(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.boot = self.root / 'boot'
        self.mods = self.root / 'modules'
        self.menu = self.boot / 'extlinux/extlinux.conf'
        self.menu.parent.mkdir(parents=True)
        self.state = ota.StateStore(self.root)
        self.old = '6.18.55-eaidk310-zramfix1'
        self.new = '6.18.55-eaidk310-wifi3'
        self.state.file.write_text(json.dumps(dict(state='COMMITTED', release=self.new)))
        text = f'DEFAULT rockchip-kernel-{self.new}\n'
        for release in (self.old, self.new):
            tree = self.mods / release
            tree.mkdir(parents=True)
            (tree / 'modules.dep').write_text('test.ko: dep.ko\ndep.ko:\n')
            for name in ['test.ko', 'dep.ko']:
                (tree / name).write_bytes(b'x')
            text += f'label rockchip-kernel-{release}\n'
            for field, name in [('LINUX', 'Image-'+release), ('INITRD', 'uInitrd-'+release), ('FDT', 'shared.dtb')]:
                (self.boot / name).write_bytes(b'x')
                text += f'    {field} /{name}\n'
            text += f'    APPEND root={release}\n'
        self.menu.write_text(text)

    def audit(self):
        return ota.kernel_inventory(self.boot, self.mods, self.state, self.new)

    def test_variants_and_default(self):
        data = self.audit()
        self.assertIn('PREVIOUS', data['protected'][self.old])
        self.assertIn('STABLE', data['protected'][self.new])
        self.assertEqual(len(data['boot_sha256']), 5)
        self.assertEqual(ota.current_default_entry(self.boot)['append'], 'root='+self.new)

    def test_missing_module(self):
        (self.mods / self.old / 'dep.ko').unlink()
        with self.assertRaisesRegex(ValueError, 'module'):
            self.audit()

    def test_invalid_dependency(self):
        (self.mods / self.new / 'modules.dep').write_text('test.ko: dep.ko\n')
        with self.assertRaisesRegex(ValueError, 'incomplete'):
            self.audit()

    def test_symlink(self):
        link = self.boot / 'shared.dtb'
        link.unlink()
        link.symlink_to(self.menu)
        with self.assertRaisesRegex(ValueError, 'symlink'):
            self.audit()

    def test_escape_and_ambiguous_menu(self):
        original = self.menu.read_text()
        for text in (original.replace('/shared.dtb', '/../state.json'), original*2,
                     original+'INCLUDE /more\n', original.replace('uInitrd-'+self.new, 'uInitrd-'+self.old)):
            self.menu.write_text(text)
            with self.assertRaises(ValueError):
                self.audit()

    def test_armed_without_candidate(self):
        self.state.file.write_text(json.dumps(dict(state='ARMED', release=self.new)))
        with self.assertRaisesRegex(ValueError, 'candidate'):
            self.audit()

    def rotation(self):
        import shutil
        self.target = '6.18.54-eaidk310-zramfix1'
        rescue = '6.12.108-eaidk310-zramfix1'
        for release in [self.target, rescue]:
            shutil.copytree(self.mods/self.old, self.mods/release)
        marker = self.mods/self.target/'.eaidk-ota-installed'
        marker.write_text('release='+self.target+'\\nbundle='+'a'*64+'\\n')
        text = self.menu.read_text()
        old_entry = text[text.index('label '):text.rindex('label ')]
        recovery = old_entry.replace(self.old, rescue)
        for prefix in ['Image','uInitrd','shared.dtb']:
            name = prefix + ('-'+rescue if prefix != 'shared.dtb' else '')
            recovery = recovery.replace('/'+name, f'/rescue/{rescue}/{prefix}')
            dst = self.boot/'rescue'/rescue/prefix
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(b'r')
            if prefix != 'shared.dtb':
                (self.boot/(prefix+'-'+self.target)).write_bytes(b'x')
        self.menu.with_name('extlinux-candidate.conf').write_text(
            text.splitlines(True)[0]+text[text.rindex('label '):])
        self.menu.write_text(text.replace(old_entry, recovery+old_entry.replace(self.old,self.target)+old_entry))
        self.state.file.write_text(json.dumps(dict(state='COMMITTED', release=self.new, commit_boot_id='a'*36)))
        self.state.history.mkdir(exist_ok=True)
        self.raw = dict(fail_closed=False, selected=0, bootcount=0, upgrade_available=0,
                        records=[dict(usable=True),dict(usable=True)])

    def offline(self):
        import contextlib, io
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(ota.cmd_offline_audit(SimpleNamespace(root=self.root)), 0)
        return json.loads(out.getvalue())

    def test_offline_merged_usr_and_corrupt_state(self):
        self.rotation()
        self.state.file.write_text('broken')
        (self.root/'usr/lib').mkdir(parents=True)
        (self.root/'lib').symlink_to('usr/lib')
        self.mods.rename(self.root/'usr/lib/modules')
        data = self.offline()
        self.assertEqual(data['state'], 'OFFLINE')
        self.assertIsNone(data['running'])
        self.assertEqual(len(data['module_counts']), 4)
        (self.root/'usr/lib/modules'/self.new/'test.ko').unlink()
        with self.assertRaisesRegex(ValueError, 'missing module'):
            self.offline()

    def test_offline_requires_rescue_in_main(self):
        (self.root/'lib').mkdir()
        self.mods.rename(self.root/'lib/modules')
        with self.assertRaisesRegex(ValueError, 'independent rescue'):
            self.offline()

    def test_offline_lib_escape(self):
        (self.root/'lib').symlink_to('/usr/lib')
        with self.assertRaisesRegex(ValueError, 'unexpected offline'):
            self.offline()

    def test_protected_and_unknown(self):
        self.rotation()
        for name in (self.old, self.new, '../escape', '6.12.108-eaidk310-zramfix1'):
            with self.assertRaises(ValueError):
                ota.retirement_plan(self.audit(), name, self.menu.read_text(), self.mods)

    def test_retirement_blocked_by_alias(self):
        self.rotation()
        text = self.menu.read_text()
        stanza = text[text.index('label rockchip-kernel-'+self.target):text.index('label rockchip-kernel-'+self.old)]
        self.menu.write_text(text+stanza.replace('label rockchip-kernel-', 'label experiment-'))
        with self.assertRaises(ValueError):
            ota.retirement_plan(self.audit(), self.target, self.menu.read_text(), self.mods)

    def test_retirement_unmanaged_files(self):
        self.rotation()
        extra = self.mods/self.target/'unexpected'
        extra.symlink_to(self.menu)
        with self.assertRaises(ValueError):
            ota.retirement_plan(self.audit(), self.target, self.menu.read_text(), self.mods)
        extra.unlink()
        extra.write_text('keep')
        with self.assertRaises(ValueError):
            ota.retirement_plan(self.audit(), self.target, self.menu.read_text(), self.mods)

    def test_raw_and_boot_gates(self):
        self.rotation()
        with self.assertRaises(ValueError):
            ota.retirement_gate(self.state.read(), self.raw, 'a'*36)
        for field in ('bootcount','upgrade_available','fail_closed','selected','records'):
            with self.assertRaises(ValueError):
                ota.retirement_gate(self.state.read(), {k:v for k,v in self.raw.items() if k!=field}, 'b'*36)

    def test_retire_and_readback(self):
        from unittest.mock import Mock, patch
        import contextlib, io
        self.rotation()
        args = SimpleNamespace(boot_dir=self.boot, modules_dir=self.mods, state_dir=self.root,
                               release=self.target, yes=False)
        backend = Mock(spec=ota.RawBootstateBackend)
        original = self.menu.read_text()
        with patch.dict(ota.cmd_prune_kernels.__globals__, _backend_or_refusal=lambda _: (backend,None)), \
                patch('os.uname', return_value=SimpleNamespace(release=self.new)), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(ota.cmd_prune_kernels(args), 0)
            self.assertEqual(original, self.menu.read_text())
            args.yes = True
            backend.inspect.side_effect = [self.raw, dict(self.raw, upgrade_available=1)]
            with self.assertRaises(ValueError):
                ota.cmd_prune_kernels(args)
            self.assertEqual(original, self.menu.read_text())
            backend.inspect.side_effect = None
            backend.inspect.return_value = self.raw
            self.assertEqual(ota.cmd_prune_kernels(args), 0)
        self.assertNotIn(self.target, self.audit()['installed'])
        self.assertFalse((self.boot/('Image-'+self.target)).exists())
        self.assertIn('PREVIOUS', self.audit()['protected'][self.old])
        self.assertTrue((self.boot/'shared.dtb').exists())
