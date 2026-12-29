#!/bin/bash
# Root only; private mount namespace, two disposable ext4 images.
set -euo pipefail
if [[ $1 != --private ]]; then
    exec unshare -m --propagation private bash "$0" --private "$@"
fi
shift
work=$(mktemp -d)
dest=$work/root
cleanup() {
    set +e
    for p in "$dest/boot" "$dest" "$work/foreign"; do
        if mountpoint -q "$p"; then umount "$p" || exit 1; fi
    done
    for dev in "${root:-}" "${boot:-}"; do
        if [[ -n $dev ]]; then losetup -d "$dev" || exit 1; fi
    done
    rm -rf --one-file-system -- "$work"
}
trap cleanup EXIT
mkdir -p "$work/tree/boot" "$work/foreign"
truncate -s 32M "$work/a" "$work/b"
mkfs.ext4 -q -d "$work/tree" "$work/a"
mkfs.ext4 -q "$work/b"
root=$(losetup --find --show "$work/a")
boot=$(losetup --find --show "$work/b")
cmd=("$@" "$root" "$boot" "$dest")
check() { "${cmd[@]}" "$1" </dev/null; }
reject() { local rc=0; check "$1" || rc=$?; [[ $rc == 100 ]]; }
before=$(sha256sum "$work/a" "$work/b")
check fsck
check ro
findmnt -n -M "$dest/boot" -O ro,nodev,noexec,nosuid
reject fsck
reject rw
check detach
[[ $(sha256sum "$work/a" "$work/b") == "$before" ]]
script -qec "$(printf '%q ' "${cmd[@]}" fsck)" /dev/null </dev/null
reject detach
rmdir "$dest"
ln -s "$work/foreign" "$dest"
reject rw
unlink "$dest"
mkdir "$dest"
mount "$boot" "$dest"
reject detach
mountpoint -q "$dest"
umount "$dest"
mount "$root" "$work/foreign"
reject fsck
reject ro
umount "$work/foreign"
check rw
touch "$dest/boot/evidence"
(cd "$dest/boot" && reject detach)
check detach
check ro
test -f "$dest/boot/evidence"
check detach
check rw
check detach
mount "$root" "$dest"
rmdir "$dest/boot"
ln -s "$work/foreign" "$dest/boot"
umount "$dest"
reject ro
if mountpoint -q "$dest"; then exit 1; fi
mount "$root" "$dest"
unlink "$dest/boot"
mkdir "$dest/boot"
umount "$dest"
# A repairable error on boot must not be masked by a clean root check.
debugfs -w -R 'set_inode_field /evidence links_count 3' "$boot"
rc=0; check fsck >"$work/log" || rc=$?
[[ $rc == 4 ]]
grep -Fq "$root:" "$work/log"
# An unreadable boot volume must roll back a partial mount.
wipefs -a "$boot"
reject rw
if mountpoint -q "$dest"; then exit 1; fi
rc=0; check fsck || rc=$?
[[ $rc == 8 || $rc == 4 ]]
echo 'rescue volumes PASS'
