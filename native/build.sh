#!/usr/bin/env bash
# Build only in Linux storage. Never install into the host.
set -euo pipefail
cd "$(dirname "$0")/.."
target=${1:-host}
profile=${2:-Development}
case $target in host|arm64) ;; *) exit 2;; esac
case $profile in Development|Full|Rescue) ;; *) exit 2;; esac
export EAIDK_HOME=${EAIDK_HOME:-$HOME/eaidk310}
out=$EAIDK_HOME/build/native/$target-$profile
mode=${3:-normal}
case $mode in
    normal) ;;
    sanitize) [[ $target-$profile == host-Development ]] || exit 2; out+=-sanitize ;;
    *) exit 2 ;;
esac
mkdir -p "$out" "$EAIDK_HOME/cache"
for d in . "$out" "$EAIDK_HOME/cache"; do
    [[ $(stat -fc %T "$d") == ext2/ext3 ]] || { echo "ext4 required: $d" >&2; exit 1; }
done
exec 9>"$out/.lock"
flock -w 30 9
deb=nlohmann-json3-dev_3.11.3-2.1_all.deb
pkg=$EAIDK_HOME/cache/$deb
if [[ ! -f $pkg ]]; then
    tmp=$(mktemp "$pkg.XXXXXXXX")
    trap 'rm -f -- "$tmp"' EXIT
    curl -fsSL --max-time 120 --retry 2 "${DEBIAN_MIRROR:-https://deb.debian.org/debian}/pool/main/n/nlohmann-json3/$deb" -o "$tmp"
    mv "$tmp" "$pkg"
fi
echo "741a6a32f61a14eaf9560ba1814b27da8e78fa3b9bed9e8867ab46316ddf3793  $pkg" | sha256sum -c -
dpkg-deb -x "$pkg" "$out/headers"
source tools/toolchain/env.sh
options=(-DCMAKE_EXPORT_COMPILE_COMMANDS=ON)
if [[ $mode == sanitize ]]; then
    options+=(-DEAIDK_SANITIZE=ON)
fi
if [[ $target == arm64 ]]; then
    options+=(-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64
        -DCMAKE_AR:FILEPATH="$CC-ar" -DCMAKE_RANLIB:FILEPATH="$CC-ranlib" -DEAIDK_OPTIMIZE_ARM=ON
        -DCMAKE_OBJCOPY="$OBJCOPY" -DCMAKE_STRIP="$STRIP" -DCMAKE_READELF="$READELF"
        -DCMAKE_SYSROOT="$EAIDK_SYSROOT" -DCMAKE_CROSSCOMPILING_EMULATOR="/usr/bin/qemu-aarch64-static;-cpu;cortex-a53;-L;$EAIDK_SYSROOT"
        -DCMAKE_CXX_FLAGS="${EAIDK_CXXFLAGS[*]} -mcpu=cortex-a53" -DCMAKE_C_FLAGS=-mcpu=cortex-a53
        -DCMAKE_C_FLAGS_RELEASE="-Os -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-Os -DNDEBUG"
        -DCMAKE_EXE_LINKER_FLAGS="${EAIDK_LDFLAGS[*]}")
else
    export CC=$HOSTCC CXX=$HOSTCXX
    unset AR AS LD NM OBJCOPY OBJDUMP STRIP READELF CROSS_COMPILE
fi
revision=${EAIDK_REVISION:-$(git rev-parse HEAD)}
[[ $revision =~ ^[0-9a-f]{40}$ ]] || exit 2
cmake -S native -B "$out" -G Ninja -DEAIDK_PROFILE="$profile" -DEAIDK_REVISION="$revision" \
    -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" -DCMAKE_BUILD_TYPE=Release "${options[@]}"
cmake --build "$out" -j "${JOBS:-4}"
if [[ $mode == sanitize ]]; then
    logs=$(mktemp -d "$out/sanitizer.XXXXXXXX")
    export EAIDK_UBSAN_MARKER="$logs/ubsan.detected"
    export ASAN_OPTIONS="detect_leaks=1:halt_on_error=1:log_path=$logs/asan"
    export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1:log_path=$logs/ubsan"
    # A subprocess expected to fail must not hide a sanitizer finding.
    rc=0
    ctest --test-dir "$out" --output-on-failure --timeout 120 || rc=$?
    if ! rmdir "$logs"; then echo "Sanitizer diagnostics: $logs" >&2; exit 1; fi
    exit "$rc"
fi
ctest --test-dir "$out" --output-on-failure --timeout 40
if [[ $target == arm64 ]]; then
    python3 -B tools/toolchain/check-abi.py "$EAIDK_SYSROOT" "$out/eaidk"
    python3 -B tools/toolchain/check-abi.py "$EAIDK_SYSROOT" "$out/eaidk-trial-feed"
    python3 -B tools/toolchain/check-abi.py "$EAIDK_SYSROOT" "$out/eaidk-versions"
fi
