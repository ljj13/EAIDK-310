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
reject audit
if mountpoint -q "$dest"; then exit 1; fi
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
reject audit
mountpoint -q "$dest/boot"
id=6.12.108-eaidk310-zramfix1
tree=$dest/lib/modules/$id
res=$dest/boot/rescue/$id
mkdir -p "$tree" "$res" "$dest/boot/extlinux"
echo example.ko: >"$tree/modules.dep"
echo fixture >"$tree/example.ko"
for f in Image uInitrd board.dtb; do echo "$f" >"$res/$f"; done
printf 'DEFAULT recovery\nLABEL recovery\nLINUX /rescue/%s/Image\nINITRD /rescue/%s/uInitrd\nFDT /rescue/%s/board.dtb\nAPPEND root=fixture\n' "$id" "$id" "$id" >"$dest/boot/extlinux/extlinux.conf"
check audit >"$work/report"
grep -q OFFLINE "$work/report"
rc=0; check status >"$work/report" || rc=$?
[[ $rc == 1 ]]
grep -q 'state:      unreadable' "$work/report"
grep -q 'seq=78' "$work/report"
mkdir -p "$dest/var/lib/eaidk-ota"
printf '{"state":"COMMITTED","release":"%s"}\n' "$id" >"$dest/var/lib/eaidk-ota/state.json"
mountpoint -q "$dest/boot"
umount "$dest/boot"
check audit >/dev/null
mountpoint -q "$dest"
if mountpoint -q "$dest/boot"; then exit 1; fi
check detach
snapshot=$(sha256sum "$work/a" "$work/b")
check status >"$work/report"
grep -q 'COMMITTED' "$work/report"
grep -q 'default recovery' "$work/report"
if mountpoint -q "$dest"; then exit 1; fi
check audit >/dev/null
[[ $(sha256sum "$work/a" "$work/b") == "$snapshot" ]]
if mountpoint -q "$dest"; then exit 1; fi
check rw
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
