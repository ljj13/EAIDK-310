#!/bin/bash
# Usage: bash rescue_install.sh BUNDLE [QEMU ...] /absolute/rescue-volumes-test
# Or: bash rescue_install.sh BUNDLE --mini /ext4/root-from-rescue_root.py
set -euo pipefail
if [[ $1 != --private ]]; then
    exec unshare -mn --propagation private bash "$0" --private "$@"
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
    if [[ -n ${mini:-} ]]; then
        for p in "$mini/proc" "$mini/dev"; do
            if mountpoint -q "$p"; then umount "$p" || exit 1; fi
        done
    fi
    for dev in "${root:-}" "${boot:-}"; do
        if [[ -n $dev ]]; then losetup -d "$dev" || exit 1; fi
    done
    rm -rf --one-file-system -- "$work"
}
trap cleanup EXIT
mini=
if [[ $1 == --mini && $# != 2 ]]; then exit 2; fi
if [[ $1 == --mini ]]; then
    # Copy the generated test root; never expose host /dev, /sys or library paths.
    mini=$work/mini
    cp -a --no-preserve=ownership "$2" "$mini"
    [[ -z $(find "$mini" \( -iname '*python*' -o -name sh -o -name bash \) -print -quit) ]]
    cp "$bundle" "$mini/"
    bundle=/${bundle##*/}
    dest=$mini/mnt/root
    mount -t proc -o ro,nosuid,nodev,noexec proc "$mini/proc"
    mount -t tmpfs -o nosuid,noexec tmpfs "$mini/dev"
    mknod -m 666 "$mini/dev/null" c 1 3
    run=(env -i LC_ALL=C /usr/sbin/chroot "$mini")
    for f in /usr/bin/findmnt /usr/sbin/{sfdisk,depmod,e2fsck} /usr/local/bin/{eaidk,eaidk-trial-feed,rescue-volumes-test}; do
        "${run[@]}" /lib/ld-linux-aarch64.so.1 --list "$f" >/dev/null
    done
    "${run[@]}" /usr/local/sbin/eaidk-rescue --help
    "${run[@]}" /usr/local/bin/eaidk list
    "${run[@]}" /usr/bin/findmnt -no FSTYPE /proc | grep -Fx proc
    "${run[@]}" /usr/sbin/sfdisk --version
    "${run[@]}" /usr/sbin/depmod --version
fi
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
if [[ -n $mini ]]; then
    for dev in "$root" "$boot"; do
        [[ $dev =~ ^/dev/loop[0-9]+$ ]]
        cp -a "$dev" "$mini/dev/"
    done
    cmd=("${run[@]}" /usr/local/bin/rescue-volumes-test "$root" "$boot" /mnt/root)
fi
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
tar -xOf "$mini$bundle" "eaidk310-linux-$id/manifest.json" | python3 -c '
import hashlib,json,pathlib,sys
root=pathlib.Path(sys.argv[1]); count=0
for m in json.load(sys.stdin)["files"]:
    name=m["path"]
    if name.startswith(("boot/", "root/lib/modules/")):
        path=root/name.removeprefix("root/")
        st=path.lstat()
        assert st.st_uid==st.st_gid==0 and st.st_nlink==1 and st.st_mode==0o100644, path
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
