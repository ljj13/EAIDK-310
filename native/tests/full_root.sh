#!/bin/bash
# Run as root inside unshare -n, with a locally verified candidate and trixie sysroot.
# binfmt_misc qemu-aarch64 must support fixed interpreter (F). No guest mounts.
set -euo pipefail
[[ $EUID == 0 && ! /proc/self/ns/net -ef /proc/1/ns/net ]]
export LC_ALL=C PATH=/usr/sbin:/usr/bin:/sbin:/bin
pkg=$(realpath "$1")
libs=$(realpath "$2/usr/lib/aarch64-linux-gnu")
(cd "$pkg" && sha256sum --strict -c SHA256SUMS)
root=$(mktemp -d)
trap 'rm -rf -- "$root"' EXIT
[[ $(findmnt -no FSTYPE -T "$root") == ext4 ]]
dpkg-deb -x "$pkg/eaidk-native-candidate_arm64.deb" "$root"
base=/opt/eaidk-native-candidate/usr/local
mkdir -p "$root"/{lib/aarch64-linux-gnu,proc,dev,tmp,sys,run,etc,state/history}
cp -L "$libs/ld-linux-aarch64.so.1" "$root/lib/"
for so in libc.so.6 libm.so.6 libgcc_s.so.1 libstdc++.so.6 libssl.so.3 libcrypto.so.3 libz.so.1 libzstd.so.1; do
    cp -L "$libs/$so" "$root/lib/aarch64-linux-gnu/"
done
python3 -I -B - "$root" <<'PY'
from pathlib import Path
import subprocess, sys, struct, zlib
root = Path(sys.argv[1])
files = [f for f in root.rglob('*') if not f.is_dir()]
notice = root/'usr/share/doc/eaidk-native-candidate/copyright'
assert notice.is_file() and not notice.is_symlink() and notice.stat().st_mode & 0o7777 == 0o644
for text in ('GNU GENERAL PUBLIC LICENSE', 'Version 2, June 1991', 'Niels Lohmann',
             'Florian Loitsch', 'Bjoern Hoehrmann', 'Permission is hereby granted'):
    assert text in notice.read_text(), text
files.remove(notice)
assert len(files) == 17
assert (root/'opt/eaidk-native-candidate/usr/local/sbin/eaidk-versions').is_file()
for f in files:
    if f.is_symlink():
        assert f.resolve(strict=True) == root/'opt/eaidk-native-candidate/usr/local/bin/eaidk'
    else:
        assert 'AArch64' in subprocess.check_output(['readelf','-h',f], text=True)
with (root/'disk').open('wb') as disk:
    for lba, seq in [(0x6400,77),(0x7800,78)]:
        disk.seek(512*lba)
        data = struct.pack('<8sII',b'EA310BS1',1,seq).ljust(508,b'\0')
        disk.write(data + struct.pack('<I',zlib.crc32(data)))
PY
echo 'console=ttyS2' > "$root/proc/cmdline"
echo '{"at":"fixture","event":"offline"}' > "$root/state/history/1.json"
cli() { timeout 15 env -i PATH=/usr/bin:/bin QEMU_CPU=cortex-a53 /usr/sbin/chroot "$root" "$@"; }
app() { cli "$base/bin/eaidk" "$@"; }
for name in health bootstate ota rescue wg; do
    [[ $(readlink "$root$base/sbin/eaidk-$name") == ../bin/eaidk ]]
    direct=$(app "$name" --help)
    alias=$(cli "$base/sbin/eaidk-$name" --help)
    [[ -n $direct && $alias == "$direct" ]]
done
app version --json
app health usb --json | python3 -I -c 'import json,sys; assert "usb" in json.load(sys.stdin)'
cli "$base/sbin/eaidk-ota" --state-dir /state --json history | grep -F fixture
inspect() { app bootstate inspect --backend raw --raw-image /disk --strict --json; }
inspect | python3 -I -c 'import json,sys; assert json.load(sys.stdin)["selected"]==1'
cli "$base/sbin/eaidk-trial-feed"
mkdir -p "$root/target/store"
versions() { cli "$base/sbin/eaidk-versions" /target/store "$@"; }
versions list
if [[ $# == 3 ]]; then
    old=3478ab8e60e47608879e2069c0a4490dab156211f4b1b67052b9d9901cc643bf
    cp -- "$3" "$root/baseline"
    new=$(sha256sum "$root$base/bin/eaidk" | cut -d' ' -f1)
    versions install /baseline "$old"
    versions activate "$old"
    versions install "$base/bin/eaidk" "$new"
    versions activate "$new"
    versions check
    cp -a "$root/lib" "$root/target/"
    target() { timeout 15 env -i QEMU_CPU=cortex-a53 /usr/sbin/chroot "$root/target" /store/eaidk version --json; }
    target
    mv "$root/target/lib" "$root/quarantine"
    if target 2>"$root/load-error"; then exit 1; fi
    grep -F ld-linux-aarch64.so.1 "$root/load-error"
    versions rollback "$old"
    versions check
    echo "$old  $root/target/store/eaidk" | sha256sum --strict -c -
    cli /target/store/eaidk version --json | grep -F 5e90c8341b4ecce99edc1bfa7900170641368420
    cp -a "$root/lib" "$root/target/"
    target | grep -F 5e90c8341b4ecce99edc1bfa7900170641368420
fi
mv "$root/lib/aarch64-linux-gnu/libssl.so.3" "$root/missing"
if app list 2>"$root/error"; then exit 1; fi
grep -F libssl.so.3 "$root/error"
echo 'PASS: isolated Full, 12 ARM64 ELF files, 5 aliases, missing-library control'
