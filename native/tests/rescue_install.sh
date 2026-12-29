#!/bin/bash
# Usage: bash rescue_install.sh BUNDLE [QEMU ...] /absolute/rescue-volumes-test
set -euo pipefail
if [[ $1 != --private ]]; then
    exec unshare -m --propagation private bash "$0" --private "$@"
fi
shift
umask 022
bundle=$(realpath "$1"); shift
work=$(mktemp -d)
dest=$work/root
cleanup() {
    set +e
    for p in "$dest/boot" "$dest"; do
        if mountpoint -q "$p"; then umount "$p" || exit 1; fi
    done
    for dev in "${root:-}" "${boot:-}"; do
        if [[ -n $dev ]]; then losetup -d "$dev" || exit 1; fi
    done
    rm -rf --one-file-system -- "$work"
}
trap cleanup EXIT
mkdir -p "$work/tree/boot" "$work/tree/usr/lib/modules" "$work/start/extlinux"
ln -s usr/lib "$work/tree/lib"
echo sentinel >"$work/start/extlinux/extlinux.conf"
truncate -s 512M "$work/a"
truncate -s 128M "$work/b"
mkfs.ext4 -q -d "$work/tree" "$work/a"
mkfs.ext4 -q -d "$work/start" "$work/b"
root=$(losetup --find --show "$work/a")
boot=$(losetup --find --show "$work/b")
cmd=("$@" "$root" "$boot" "$dest")
install_kernel() { "${cmd[@]}" kernel-install "$bundle" "$@" >"$work/log"; }
reject() {
    local rc=0
    install_kernel "$@" || rc=$?
    [[ $rc == 100 ]] && ! grep -q KERNEL_INSTALL=PASS "$work/log" || exit 1
}
before=$(sha256sum "$work/a" "$work/b")
reject --yes --yes
reject --force
install_kernel
grep -q 'DRY RUN' "$work/log"
[[ $(sha256sum "$work/a" "$work/b") == "$before" ]]
id=${bundle##*/}; id=${id#eaidk310-linux-}; id=${id%.tar.zst}
[[ $id =~ ^6\.[0-9]+\.[0-9]+-eaidk310-[a-z0-9]+$ ]]
image=$dest/boot/Image-$id
mods=$dest/lib/modules/$id
"${cmd[@]}" ro
reject --yes
"${cmd[@]}" detach
"${cmd[@]}" rw
ln -s "$work" "$dest/boot/dtb"
reject --yes
unlink "$dest/boot/dtb"
[[ ! -e $mods && ! -e $image ]]
fallocate -l 95M "$dest/boot/fill"
reject --yes
rm "$dest/boot/fill"
mkdir "$mods"; echo old >"$mods/sentinel"
echo old >"$image"
"${cmd[@]}" detach
install_kernel --yes
grep -Fx "KERNEL_INSTALL=PASS release=$id" "$work/log"
if mountpoint -q "$dest"; then exit 1; fi
"${cmd[@]}" ro
grep -Fx old "$dest"/boot/.eaidk-recovery-*/Image-"$id"
grep -Fx old "$dest"/lib/modules/.eaidk-recovery-*/"$id"/sentinel
grep -Fx sentinel "$dest/boot/extlinux/extlinux.conf"
[[ ! -e $mods/sentinel ]]
tar -xOf "$bundle" "eaidk310-linux-$id/manifest.json" | python3 -c '
import hashlib,json,pathlib,sys
root=pathlib.Path(sys.argv[1]); count=0
for m in json.load(sys.stdin)["files"]:
    name=m["path"]
    if name.startswith(("boot/", "root/lib/modules/")):
        path=root/name.removeprefix("root/")
        assert path.stat().st_size==m["size"] and hashlib.sha256(path.read_bytes()).hexdigest()==m["sha256"], path
        count+=1
assert count>2700
print("remount readback",count)' "$dest"
"${cmd[@]}" detach
if [[ ${EAIDK_TEST_RETRY:-0} == 1 ]]; then
    "${cmd[@]}" rw
    echo corrupt >"$image"
    EAIDK_TEST_DAMAGE=1 reject --yes
    [[ $(stat -c %s "$image") == 1 ]]
    mountpoint -q "$dest/boot"
    install_kernel --yes
    grep -Fx "KERNEL_INSTALL=PASS release=$id" "$work/log"
    [[ $(stat -c %s "$image") -gt 5242880 ]]
    "${cmd[@]}" detach
fi
"${cmd[@]}" fsck </dev/null
