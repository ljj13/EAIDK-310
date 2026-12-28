"""Select a signed upstream patch for a disposable P7 checkout, never publish."""
import argparse
import json
import re
import shutil
import subprocess
from pathlib import Path

BASE = '6.18.71'
SUFFIX = '-eaidk310-wifi3'
CDN = 'https://cdn.kernel.org/pub/linux/kernel/v6.x/'
SIGNER = '647F28654894E3BD457199BE38DBBDC86092693E'


def patch(v):
    if not re.fullmatch(r'6\.18\.[1-9][0-9]{0,4}', v):
        raise ValueError(f'not a 6.18.y patch: {v!r}')
    return int(v.split('.')[-1])


def select(upstream, releases):
    latest = max((r['version'] for r in upstream['releases']
                  if r['moniker'] in ('longterm', 'stable') and not r.get('iseol')
                  and re.fullmatch(r'6\.18\.[1-9][0-9]{0,4}', r['version'])), key=patch)
    published = max((m[1] for r in releases if not r['draft'] and not r['prerelease']
                     for a in r['assets'] if (m := re.fullmatch(
                         r'eaidk310-linux-(6\.18\.[1-9][0-9]{0,4})-eaidk310-[\w.-]+\.tar\.zst', a['name']))), key=patch)
    if patch(latest) < max(patch(published), patch(BASE)):
        raise ValueError('upstream feed behind published or reviewed kernel')
    return latest, published


def lock_for(v, sums):
    patch(v)
    name = f'linux-{v}.tar'
    digest, = [row.split()[0] for row in sums.splitlines()
               if re.fullmatch('[0-9a-f]{64} +\\*?' + re.escape(name + '.xz'), row)]
    return dict(kernel_version=v, localversion=SUFFIX, expected_release=v+SUFFIX,
                archive_url=CDN+name+'.xz', signature_url=CDN+name+'.sign',
                archive_sha256=digest, signer_fingerprint=SIGNER)


def prepare(root, v, sums):
    lock = lock_for(v, sums)
    src = root / ('linux-' + BASE + SUFFIX)
    dst = root / ('linux-' + v + SUFFIX)
    if dst.exists():
        if json.loads((dst/'source-lock.json').read_text()) != lock:
            raise ValueError('committed source-lock differs from upstream')
        return
    if patch(v) <= patch(BASE):
        raise ValueError('cannot generate earlier version')
    meta = json.loads((src/'release-metadata.json').read_text())
    for key in ('kernel_version', 'kernel_release', 'bundle_dtb_name', 'bundle_name', 'uimage_name'):
        meta[key] = meta[key].replace(BASE, v)
    # Preserve the immutable historical deployment baseline; CI never deploys.
    dst.mkdir()
    for key, data in [('source-lock', lock), ('release-metadata', meta)]:
        (dst/(key+'.json')).write_text(json.dumps(data, indent=2)+'\n')
    (dst/'config').mkdir()
    shutil.copyfile(src/f'config/eaidk310-{BASE}-wifi3.config', dst/f'config/eaidk310-{v}-wifi3.config')
    shutil.copytree(src/'dts', dst/'dts')


def fetch(url):
    return subprocess.check_output(['curl', '-fsSL', '--retry', '3', '--max-time', '90', url], text=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--prepare')
    parser.add_argument('--releases', type=Path)
    args = parser.parse_args()
    if args.prepare:
        prepare(Path('kernel'), args.prepare, fetch(CDN+'sha256sums.asc'))
    else:
        latest, published = select(json.loads(fetch('https://www.kernel.org/releases.json')),
                                   json.loads(args.releases.read_text()))
        print(f'latest={latest}\npublished={published}\nupdate={str(latest != published).lower()}')
