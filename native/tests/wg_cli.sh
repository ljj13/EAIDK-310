#!/bin/bash
# ARM64 alias and lock smoke test in a throwaway root, with no service manager.
set -euo pipefail
[[ $EUID == 0 && ! /proc/self/ns/net -ef /proc/1/ns/net ]]
root=$(mktemp -d)
trap 'rm -rf -- "$root"' EXIT
mkdir -p "$root"/{etc/eaidk-wg,run,usr/local/sbin,lib/aarch64-linux-gnu}
install -m755 "$1" "$root/eaidk"
install -m755 /usr/bin/qemu-aarch64-static "$root/qemu"
ln -s /eaidk "$root/usr/local/sbin/eaidk-wg"
libs=$2/usr/lib/aarch64-linux-gnu
cp -L "$libs/ld-linux-aarch64.so.1" "$root/lib/"
for lib in libc.so.6 libstdc++.so.6 libgcc_s.so.1 libz.so.1 libzstd.so.1 libm.so.6 libssl.so.3 libcrypto.so.3; do
    cp -L "$libs/$lib" "$root/lib/aarch64-linux-gnu/"
done
cli() { chroot "$root" /qemu -cpu cortex-a53 "$@"; }
reject() {
    local rc=0
    cli "$@" 2>"$root/error" || rc=$?
    [[ $rc == 1 ]]
}
for role in board server; do
    echo "$role" > "$root/etc/eaidk-wg/role"
    touch "$root/etc/eaidk-wg/$role.env"
    cli /usr/local/sbin/eaidk-wg --help | grep -F 'uninstall --yes'
    reject /eaidk wg uninstall
    grep -F 'pass --yes' "$root/error"
    exec 9>"$root/run/eaidk-wg-management.lock"
    flock -n 9
    for op in recover 'uninstall --yes' 'policy guard' 'firewall apply'; do
        read -ra args <<< "$op"
        reject /usr/local/sbin/eaidk-wg "${args[@]}"
        grep -q 'lock' "$root/error"
    done
    exec 9>&-
    reject /eaidk wg uninstall --yes
    [[ -f $root/etc/eaidk-wg/$role.env && -f $root/etc/eaidk-wg/role ]]
done
echo 'WG CLI alias, lock contention and missing systemctl passed'
