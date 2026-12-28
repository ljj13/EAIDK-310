import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import migrate_boot as m


class Migration(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.boot = b = Path(tmp.name).resolve()
        (b / 'extlinux').mkdir()
        (b / m.OLD / 'rockchip').mkdir(parents=True)
        (b / 'dtb').symlink_to(m.OLD)
        def entry(name, rel, dtb):
            dep = b / 'modules' / rel / 'modules.dep'
            dep.parent.mkdir(parents=True, exist_ok=True)
            dep.write_text('example.ko:\n')
            text = 'label ' + m.PREFIX + name + '\n'
            suffix = '' if rel == m.RESCUE else '-' + rel
            for key, src in [('LINUX', 'Image' + suffix), ('INITRD', 'uInitrd' + suffix),
                             ('FDT', 'dtb/rockchip/rk3328-eaidk-310' + dtb + '.dtb')]:
                (b / src).write_text(src)
                text += f'    {key} /{src}\n'
            return text + '    APPEND root=UUID=test rootwait\n'
        default = 'default ' + m.PREFIX + m.STABLE
        (b / m.NORMAL).write_text(default + '\n' + entry(m.RESCUE, m.RESCUE, '') +
            entry(m.PREVIOUS, m.PREVIOUS, '-prev') + entry(m.STABLE, m.STABLE, '-wifi3') +
            entry('6.18.55-eaidk310-wifi-p10a', m.STABLE, '-p10a'))
        (b / m.CAND).write_text(default + '-test\n' + entry(m.STABLE+'-test', m.STABLE, '-wifi3'))

    def plan(self):
        return m.plan(self.boot, self.boot / 'modules', 'test')

    def check_paths(self):
        for menu in (m.NORMAL, m.CAND):
            _, entries = m.parse((self.boot / menu).read_text(), 'test')
            for obj in entries.values():
                for field in ('LINUX', 'INITRD', 'FDT'):
                    self.assertTrue((self.boot / obj[field][1:]).is_file())

    def test_retirement(self):
        spec = self.plan()
        m.publish(self.boot, spec)
        self.assertFalse((self.boot / 'dtb').is_symlink())
        (self.boot / m.OLD).rename(self.boot / 'detached')
        (self.boot / 'Image').unlink()
        (self.boot / 'uInitrd').unlink()
        self.check_paths()
        self.assertEqual(m.sha(self.boot / m.CAND), spec['sources'][m.CAND])
        self.assertEqual((self.boot / m.RES / m.DTB).stat().st_nlink, 1)

    def test_interrupted_before_menu_replace(self):
        with patch.object(m.os, 'replace', side_effect=OSError('fault')):
            with self.assertRaises(OSError):
                m.publish(self.boot, self.plan())
        self.check_paths()

    def test_changed_image(self):
        spec = self.plan()
        (self.boot / 'Image').write_text('changed')
        with self.assertRaises(ValueError):
            m.publish(self.boot, spec)
        self.assertTrue((self.boot / 'dtb').is_symlink())

    def test_missing_module_index(self):
        (self.boot / 'modules' / m.PREVIOUS / 'modules.dep').unlink()
        with self.assertRaises(FileNotFoundError):
            self.plan()

    def test_wrong_root(self):
        with self.assertRaises(ValueError):
            m.plan(self.boot, self.boot / 'modules', 'other')

    def test_dtb_escape(self):
        dtb = self.boot / 'dtb/rockchip' / m.DTB
        dtb.unlink()
        dtb.symlink_to(self.boot / 'Image')
        with self.assertRaises(ValueError):
            self.plan()
