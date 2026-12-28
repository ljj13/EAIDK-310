import json
import tempfile
import unittest
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lts_candidate as ci


class Candidate(unittest.TestCase):
    def test_select(self):
        feed = dict(releases=[dict(version=v, moniker='longterm') for v in
                              ('6.18.9','6.18.71','6.18.72-rc1','6.19.1')])
        releases = [dict(draft=False, prerelease=False, assets=[dict(
            name='eaidk310-linux-6.18.55-eaidk310-zramfix1.tar.zst')])]
        self.assertEqual(ci.select(feed, releases), ('6.18.71','6.18.55'))
        releases[0]['assets'].append(dict(name='eaidk310-linux-6.18.71-eaidk310-wifi3.tar.zst'))
        self.assertEqual(ci.select(feed, releases), ('6.18.71','6.18.71'))
        feed['releases'][1]['iseol'] = True
        with self.assertRaises(ValueError):
            ci.select(feed, releases)

    def test_invalid(self):
        for v in ('6.18.72-rc1', '6.19.1', '6.18.72/../x', '6.18.72'):
            with self.assertRaises(ValueError):
                ci.lock_for(v, '')

    def test_reviewed_lock(self):
        root = Path(__file__).resolve().parents[1]/'kernel'
        with self.assertRaisesRegex(ValueError, 'differs'):
            ci.prepare(root, ci.BASE, 'a'*64+'  linux-6.18.71.tar.xz')

    def test_next(self):
        root = Path(__file__).resolve().parents[1]/'kernel'
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp)
            ci.shutil.copytree(root/('linux-'+ci.BASE+ci.SUFFIX),dest/('linux-'+ci.BASE+ci.SUFFIX))
            ci.prepare(dest,'6.18.72','b'*64+'  linux-6.18.72.tar.xz')
            path = dest/('linux-6.18.72'+ci.SUFFIX)
            self.assertEqual(json.loads((path/'release-metadata.json').read_text())['kernel_release'], '6.18.72'+ci.SUFFIX)
            self.assertTrue((path/'config/eaidk310-6.18.72-wifi3.config').is_file())
