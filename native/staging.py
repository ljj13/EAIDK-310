"""Build host only: populate or remove a private, otherwise empty DESTDIR."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import stat


def require(condition, path):
    if not condition:
        raise ValueError(f'unsafe staging path or unexpected contents: {path}')


def digest(path):
    with path.open('rb') as source:
        return hashlib.file_digest(source, 'sha256').hexdigest()


def layout(build):
    names = (build/'registry.inc').read_text().splitlines()
    applets = [line[7:-1] for line in names]
    expected = ['health', 'bootstate', 'rescue']
    require(applets in (expected, expected+['ota', 'wg']), build)
    require(names == [f'APPLET({name})' for name in applets], build)
    files = {'usr/local/bin/eaidk': build/'eaidk', 'usr/local/sbin/eaidk-trial-feed': build/'eaidk-trial-feed'}
    files['usr/local/sbin/eaidk-versions'] = build/'eaidk-versions'
    links = {f'usr/local/sbin/eaidk-{name}': '../bin/eaidk' for name in applets}
    return files, links


def stage(action, build, root):
    uid = os.geteuid()
    require(uid != 0 and root.is_absolute() and root != Path('/') and root.resolve(strict=True) == root, root)
    for parent in root.parents:
        info = parent.stat()
        require(info.st_uid in (0, uid) and (not info.st_mode & 0o022 or info.st_mode & stat.S_ISVTX), parent)
    info = root.stat()
    require(info.st_uid == uid and stat.S_IMODE(info.st_mode) == 0o700 and not root.is_mount(), root)
    fd = os.open(root, os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        files, links = layout(build)
        dirs = ['usr', 'usr/local', 'usr/local/bin', 'usr/local/sbin']
        hashes = {name: digest(src) for name, src in files.items()}
        if action == 'install':
            require(not any(root.iterdir()), root)
            for d in dirs:
                (root/d).mkdir()
                (root/d).chmod(0o755)
            for name, src in files.items():
                with (root/name).open('xb') as dest:
                    dest.write(src.read_bytes())
                    os.fchmod(dest.fileno(), 0o755)
            for name, target in links.items():
                (root/name).symlink_to(target)
        # Validate the whole fixed layout before the first unlink; never follow
        # a directory link, expand a wildcard for removal or trust a supplied manifest.
        paths = set(dirs) | files.keys() | links.keys()
        for d in ['', *dirs]:
            directory = root/d
            st = directory.lstat()
            require(stat.S_ISDIR(st.st_mode) and st.st_uid == uid and st.st_dev == info.st_dev
                    and not st.st_mode & 0o022, directory)
            expected = {Path(p).name for p in paths if Path(p).parent == Path(d)}
            require(set(os.listdir(directory)) == expected, directory)
        for name, sha in hashes.items():
            path = root/name
            st = path.lstat()
            require(stat.S_ISREG(st.st_mode) and st.st_nlink == 1 and st.st_uid == uid
                    and stat.S_IMODE(st.st_mode) == 0o755 and digest(path) == sha, path)
        for name, target in links.items():
            require(os.readlink(root/name) == target and (root/name).samefile(root/'usr/local/bin/eaidk'), name)
        if action == 'uninstall':
            for name in [*links, *files]:
                (root/name).unlink()
            for d in reversed(dirs):
                (root/d).rmdir()
        return {'files': hashes, 'links': links}
    finally:
        os.close(fd)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['install', 'verify', 'uninstall'])
    parser.add_argument('build', type=Path)
    args = parser.parse_args()
    if not os.environ.get('DESTDIR'):
        parser.error('set DESTDIR to an absolute private staging directory')
    print(json.dumps(stage(args.action, args.build, Path(os.environ['DESTDIR'])), sort_keys=True))
