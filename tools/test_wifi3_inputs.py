import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest
from types import SimpleNamespace

spec = importlib.util.spec_from_file_location('release_kernel', Path(__file__).with_name('release-kernel.py'))
pipeline = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pipeline)


class RenderTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def engine(self, version='6.18.71'):
        obj = pipeline.Engine(SimpleNamespace(version=version + '-eaidk310-wifi3',
                              work_root=self.root, cache_root=None, output_dir=None, jobs=1))
        obj.run_dir = self.root
        return obj

    def test_stable_and_candidate(self):
        obj = self.engine()
        obj.render_inputs()
        helper = obj.release_dir / 'scripts/deploy-rescue-tf.sh'
        subprocess.run(['bash', '-n', helper], check=True)
        text = helper.read_text()
        for row in obj.meta['stable_baseline'][:3]:
            self.assertEqual(text.count(row.split()[1]), 3)
        self.assertIn('rk3328-eaidk-310-6.18.71-wifi3.dtb', text)
        self.assertIn('RELEASE="6.18.71-eaidk310-wifi3"', text)

    def test_resume_refuses_drift(self):
        self.engine().render_inputs()
        self.engine().render_inputs()
        (self.root / 'inputs/initramfs/modules').write_text('changed')
        with self.assertRaisesRegex(pipeline.Fail, 'input changed'):
            self.engine().render_inputs()

    def test_wrong_release(self):
        obj = self.engine()
        obj.release = '6.18.71-eaidk310-wifi2'
        with self.assertRaises(pipeline.Fail):
            obj.render_inputs()

    def test_historical_version_stays_in_place(self):
        obj = self.engine('6.18.55')
        original = obj.release_dir
        obj.render_inputs()
        self.assertEqual(original, obj.release_dir)
        self.assertFalse((self.root / 'inputs').exists())
