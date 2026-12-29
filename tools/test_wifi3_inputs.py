import hashlib
import os
import shutil
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch
from types import SimpleNamespace

spec = importlib.util.spec_from_file_location('release_kernel', Path(__file__).with_name('release-kernel.py'))
pipeline = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pipeline)


class RenderTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()

    def engine(self, version='6.18.71'):
        # Only exercise the pure renderer on Windows, never execute build stages.
        with patch.object(pipeline.platform, 'system', return_value='Linux'):
            obj = pipeline.Engine(SimpleNamespace(version=version + '-eaidk310-wifi3',
                                  work_root=self.root, cache_root=None, output_dir=None, jobs=1))
        obj.run_dir = self.root
        return obj

    def test_historical_default(self):
        self.assertEqual(self.engine().toolchain_identity(), {'profile': 'historical'})

    def test_new_profile_rejects_drift(self):
        obj = self.engine()
        obj.profile = 'gnu16'
        for key in ('gcc', 'gcc_target', 'binutils'):
            live = dict(gcc='16.2.0', gcc_target='aarch64-linux-gnu',
                        binutils='GNU ld (GNU Binutils) 2.47.20260726')
            live[key] = 'unexpected'
            with patch.object(obj, 'probe_tool_versions', return_value=live), \
                    self.assertRaisesRegex(pipeline.Fail, 'toolchain drift: ' + key):
                obj.toolchain_identity()

    def test_profile_change_refused_before_invalidation(self):
        obj = self.engine()
        (self.root / 'state.json').write_text('{"toolchain_identity":{"profile":"gnu16"}}')
        with patch.object(obj, '_latest_resumable_run', return_value=self.root), \
                patch.object(obj, '_invalidate_from') as reset, \
                self.assertRaisesRegex(pipeline.Fail, 'toolchain identity changed'):
            obj.run_pipeline(SimpleNamespace(run_id='test', resume=True, from_stage='INIT'))
        reset.assert_not_called()

    def test_stable_and_candidate(self):
        obj = self.engine()
        obj.render_inputs()
        helper = obj.release_dir / 'scripts/deploy-rescue-tf.sh'
        shell = ['bash']
        if os.name == 'nt':
            git_bash = Path(shutil.which('git')).parents[1] / 'bin/bash.exe'
            shell = [str(git_bash)] if git_bash.exists() else ['wsl.exe', '--exec', 'bash']
        subprocess.run(shell + ['-n'], input=helper.read_bytes(), check=True)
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

    def test_p12_pre_refactor_input_digest(self):
        obj = self.engine()
        obj.render_inputs()
        digest = hashlib.sha256()
        for path in sorted(obj.release_dir.rglob('*')):
            if path.is_file():
                digest.update(path.relative_to(obj.release_dir).as_posix().encode() + b'\0'
                              + hashlib.sha256(path.read_bytes()).digest())
        self.assertEqual(digest.hexdigest(),
                         '9550c59c11f7a2abb721ce4ba2b46115069deef539b543d6b23b30683c871686')

    def test_mixed_baseline_rejected(self):
        obj = self.engine()
        rows = obj.meta['stable_baseline']
        rows[1] = rows[1].replace('6.18.55', '6.18.71')
        with self.assertRaisesRegex(pipeline.Fail, 'baseline'):
            obj.render_inputs()

    def test_inputs_must_be_private(self):
        (self.root / 'inputs').symlink_to(self.root)
        with self.assertRaisesRegex(pipeline.Fail, 'unsafe'):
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
