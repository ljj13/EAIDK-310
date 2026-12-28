"""Space estimates use destination allocation units and aggregate shared mounts."""
import os
import pathlib
import runpy
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

if os.name != 'nt':
    ota = SimpleNamespace(**runpy.run_path(str(pathlib.Path(__file__).resolve().parents[1] / 'eaidk-ota')))


@unittest.skipIf(os.name == 'nt', 'requires Linux statvfs')
class InstallSpace(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = pathlib.Path(tmp.name)
        self.boot = root / 'boot'
        self.mods = root / 'modules'
        self.tree = root / 'src'
        for directory in (self.boot, self.mods, self.tree):
            directory.mkdir()
        self.image = root / 'Image'
        self.image.write_bytes(b'x' * 8193)
        (self.tree / 'test.ko').write_bytes(b'x' * 4097)
        (self.tree / 'modules.dep').write_text('test.ko:\n')

    def plan(self):
        return ota.install_space(self.boot, self.mods, {self.image: self.boot / 'Image'}, self.tree)

    def test_round_up_and_allowance(self):
        plan = self.plan()
        self.assertTrue(plan['space_ok'])
        self.assertTrue(plan['shared_filesystem'])
        self.assertGreater(plan['required_boot_bytes'], self.image.stat().st_size)
        self.assertGreater(plan['required_rootfs_bytes'], 4097)

    def test_shared_free_not_counted_twice(self):
        plan = self.plan()
        free = max(plan['required_boot_bytes'], plan['required_rootfs_bytes'])
        with patch('shutil.disk_usage', return_value=SimpleNamespace(free=free)):
            self.assertFalse(self.plan()['space_ok'])

    def test_existing_identical_image(self):
        need = self.plan()['required_boot_bytes']
        dst = self.boot / 'Image'
        dst.write_bytes(self.image.read_bytes())
        self.assertLess(self.plan()['required_boot_bytes'], need)
        dst.write_bytes(b'other')
        with self.assertRaises(ValueError):
            self.plan()

    def test_unsafe_inputs(self):
        link = self.tree / 'link'
        link.symlink_to(self.image)
        with self.assertRaises(ValueError):
            self.plan()
        link.unlink()
        (self.boot / 'Image').symlink_to(self.image)
        with self.assertRaises(ValueError):
            self.plan()

    def test_missing_dependency_before_boot_write(self):
        (self.tree / 'test.ko').unlink()
        with self.assertRaises(ValueError):
            self.plan()
        self.assertEqual(list(self.boot.iterdir()), [])
