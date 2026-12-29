#!/bin/bash
# Run from the repository root on a disposable Linux build machine with
# qemu-aarch64 binfmt enabled. No system service or external endpoint needed.
set -euo pipefail
ulimit -c 0
[[ $EUID == 0 && $# == 5 ]] || { echo 'usage: sudo bash native/tests/wg_suite.sh USER EAIDK_HOME HOST_BUILD ARM_BUILD IPERF3' >&2; exit 2; }
user=$1
[[ $(id -u "$user") != 0 ]]
base=$(realpath -e "$2")
host=$(realpath -e "$3")
arm=$(realpath -e "$4")
iperf=$(realpath -e "$5")
sysroot=$base/sysroots/trixie-arm64-76bbca75e877f43f
export P14_HOST_LIB=$base/toolchains/gnu-16.2.0-2.47/lib64
unset PYTHONOPTIMIZE
ns() { timeout -k 5 120 unshare -n -- "$@"; }
loop() {
    ns bash -ec 'ip link set lo up; exec runuser -u "$1" -- env LD_LIBRARY_PATH="$P14_HOST_LIB" "${@:2}"' _ "$user" "$@"
}
ns bash native/tests/wg_units.sh "$arm/eaidk"
ns bash native/tests/wg_cli.sh "$arm/eaidk" "$sysroot"
ns python3 -I -B native/tests/wg_handoff.py "$host/eaidk" "$arm/eaidk" "$sysroot"
for dir in "$host" "$arm"; do
    echo "WG isolated tests: $dir"
    runner=()
    if [[ $dir == "$arm" ]]; then
        runner=(/usr/bin/qemu-aarch64-static -cpu cortex-a53 -L "$sysroot")
    fi
    loop "${runner[@]}" "$dir/wg-guard-test"
    loop python3 -I -B native/tests/wg_tls.py "${runner[@]}" "$dir/wg-cert-test"
    for role in policy server; do
        ns env LD_LIBRARY_PATH="$P14_HOST_LIB" bash "native/tests/wg_$role.sh" "${runner[@]}" "$dir/wg-$role-test"
    done
    ns env LD_LIBRARY_PATH="$P14_HOST_LIB" "${runner[@]}" "$dir/wg-uninstall-test"
    loop python3 -I -B native/tests/wg_benchmark.py "$iperf" "${runner[@]}" "$dir/wg-probes-test"
done
