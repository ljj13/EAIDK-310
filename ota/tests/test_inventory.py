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
