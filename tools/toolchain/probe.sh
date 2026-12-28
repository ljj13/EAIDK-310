#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source "$here/env.sh"
export LC_ALL=C
sysroot=$(python3 -B "$here/sysroot.py")
[[ $($CC -print-sysroot) == "$sysroot" ]]
dir=${EAIDK_HOME:-$HOME/eaidk310}/build/probes
mkdir -p "$dir"
cd "$dir"
[[ $(findmnt -T . -no FSTYPE) == ext4 ]]
for tool in CC CXX HOSTCC HOSTCXX AR AS LD NM OBJCOPY OBJDUMP STRIP READELF; do
    path=${!tool}
    printf '%s=%s ' "$tool" "$(realpath -e "$path")"
    "$path" --version | sed -n '1p'
done
for compiler in "$CC" "$CXX" "$HOSTCC" "$HOSTCXX"; do
    [[ $($compiler -dumpfullversion) == 16.2.0 ]]
    for tool in as ld; do
        expected=${HOSTCC%/*}/$tool
        if [[ $compiler == "$CROSS_COMPILE"* ]]; then expected=$CROSS_COMPILE$tool; fi
        [[ $($compiler -print-prog-name="$tool") -ef $expected ]]
        "$expected" --version | grep -F '2.47.20260726' >/dev/null
    done
done
flags=(-Wall -Wextra -pedantic-errors -O2)
"$HOSTCC" "${flags[@]}" -std=c23 "$here/probe.c" -o host-c
"$HOSTCXX" "${flags[@]}" -std=c++23 "$here/probe.cpp" -o host-cpp
./host-c
./host-cpp
"$CC" "${flags[@]}" -std=c23 "$here/probe.c" -o arm-c
"$CXX" "${flags[@]}" -std=c++23 "$here/probe.cpp" -o wrong-runtime
if python3 -B "$here/check-abi.py" "$sysroot" wrong-runtime >negative.log 2>&1; then
    echo 'unexpected acceptance of GCC 16 runtime symbols' >&2
    exit 1
fi
grep -F 'GLIBCXX_3.4.36' negative.log
"$CXX" "${flags[@]}" "${EAIDK_CXXFLAGS[@]}" "${EAIDK_LDFLAGS[@]}" -std=c++23 \
    "$here/probe.cpp" -Wl,-Map=link.map -o arm-cpp
grep -F "LOAD $sysroot/usr/lib/gcc/aarch64-linux-gnu/14/libstdc++.so" link.map
python3 -B "$here/check-abi.py" "$sysroot" arm-c arm-cpp
for exe in arm-c arm-cpp; do
    timeout 20 env -i PATH=/usr/bin:/bin qemu-aarch64-static -cpu cortex-a53 -L "$sysroot" "./$exe"
done
