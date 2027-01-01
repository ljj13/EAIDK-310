#!/usr/bin/env bash
# Run in a clean ext4 checkout after native-arm64; never package these samples.
set -euo pipefail
cd "$(dirname "$0")/.."
export EAIDK_HOME=${EAIDK_HOME:-$HOME/eaidk310}
source tools/toolchain/env.sh
base=$EAIDK_HOME/build/native/arm64-Full
rev=${EAIDK_REVISION:-$(git rev-parse HEAD)}
[[ $rev =~ ^[0-9a-f]{40}$ && $(stat -fc %T .) == ext2/ext3 && $(stat -fc %T "$base") == ext2/ext3 ]]
out=$(mktemp -d "$EAIDK_HOME/build/compare.XXXXXXXX")
echo "$out"
cd "$out"
src=$OLDPWD
cat >capture <<'EOF'
#!/bin/bash
set -eu
cp -- "$2" "$2.unstripped"
exec "$REAL_STRIP" "$@"
EOF
chmod 700 capture
export REAL_STRIP=$STRIP
mkdir obj
cp -al "$base/headers" obj/
measure() {
    local name=$1 opt=$2 link=${3:-} bin
    local -a plugin=()
    if [[ $name == lto ]]; then
        plugin=(-DCMAKE_AR="${CROSS_COMPILE}gcc-ar" -DCMAKE_RANLIB="${CROSS_COMPILE}gcc-ranlib")
    fi
    mkdir "$name"
    cmake -S "$src/native" -B obj -G Ninja "${plugin[@]}" -DEAIDK_OPTIMIZE_ARM=OFF -DEAIDK_PROFILE=Full -DEAIDK_REVISION="$rev" \
        -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" -DCMAKE_SYSROOT="$EAIDK_SYSROOT" \
        -DCMAKE_OBJCOPY="$OBJCOPY" -DCMAKE_READELF="$READELF" -DCMAKE_STRIP="$out/capture" \
        -DCMAKE_CROSSCOMPILING_EMULATOR="/usr/bin/qemu-aarch64-static;-cpu;cortex-a53;-L;$EAIDK_SYSROOT" \
        -DCMAKE_C_FLAGS=-mcpu=cortex-a53 -DCMAKE_CXX_FLAGS="${EAIDK_CXXFLAGS[*]} -mcpu=cortex-a53" \
        -DCMAKE_C_FLAGS_RELEASE="$opt -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="$opt -DNDEBUG" \
        -DCMAKE_EXE_LINKER_FLAGS="${EAIDK_LDFLAGS[*]} $link -Wl,-Map,link.map" >"$name/config.log"
    cmake --build obj --target eaidk -j "${JOBS:-6}" >"$name/build.log" 2>&1 || { tail -20 "$name/build.log"; return 1; }
    cp obj/link.map "$name/"
    for bin in eaidk eaidk-trial-feed eaidk-versions; do
        cp obj/"$bin"{,.debug,.unstripped} "$name/"
        stat -c '%n %s' "$name/$bin"{,.debug,.unstripped}
        python3 -B "$src/tools/toolchain/check-abi.py" "$EAIDK_SYSROOT" "$name/$bin"
    done
    ctest --test-dir obj --timeout 60 --output-on-failure -R '^(help|version|list|reject|health-cli|rescue-help|split-symbols|bootstate-diff|native-staging)$' >"$name/tests.log" || { tail -30 "$name/tests.log"; return 1; }
    grep '100% tests passed' "$name/tests.log"
}
sections='-Os -ffunction-sections -fdata-sections'
if [[ ${1:-} == lto ]]; then
    measure lto "$sections -flto=6" -Wl,--gc-sections
    exit 0
fi
measure O3 -O3
measure O2 -O2
measure Os -Os
measure sections "$sections"
measure gc "$sections" -Wl,--gc-sections
measure static-cxx "$sections" '-Wl,--gc-sections -static-libstdc++'
grep -Fm1 "$EAIDK_SYSROOT/usr/lib/gcc/aarch64-linux-gnu/14/libstdc++.a(" static-cxx/link.map
measure lto "$sections -flto=6" -Wl,--gc-sections
