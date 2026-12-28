#!/usr/bin/env bash
# Out-of-tree release builds; never install into the host distribution.
set -euo pipefail
umask 022
here=$(cd "$(dirname "$0")" && pwd)
export LC_ALL=C
base=${EAIDK_HOME:-$HOME/eaidk310}
[[ $base = /* && $base != *' '* && $EUID != 0 ]]
mkdir -p "$base"
[[ $(findmnt -no FSTYPE -T "$base") = ext4 ]]
cd "$base"
base=$PWD
prefix=$base/toolchains/gnu-16.2.0-2.47
work=$base/build/gnu-16.2.0-2.47
cache=$base/cache/gnu
mkdir -p "$work" "$cache"
exec 9>"$work/build.lock"
flock -n 9
unset GCC_EXEC_PREFIX COMPILER_PATH LIBRARY_PATH CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LD_LIBRARY_PATH CFLAGS CXXFLAGS LDFLAGS MAKEFLAGS
export PATH=/usr/bin:/bin CC=/usr/bin/gcc CXX=/usr/bin/g++
jobs=${JOBS:-8}
fetch() {
    local file=${1##*/}.tar.xz
    if ! test -f "$cache/$file"; then
        curl --proto '=https' -fsSL --retry 3 "${GNU_MIRROR:-https://ftp.gnu.org/gnu}/$1.tar.xz" -o "$cache/$file.part"
        echo "$2  $cache/$file.part" | sha256sum -c -
        mv "$cache/$file.part" "$cache/$file"
    fi
    echo "$2  $cache/$file" | sha256sum -c -
    if ! test -e "$work/$file.ready"; then
        mkdir "$work/$file.tmp"
        tar -xJf "$cache/$file" -C "$work/$file.tmp" --strip-components=1
        mv "$work/$file.tmp" "$work/${1##*/}"
        touch "$work/$file.ready"
    fi
}
fetch binutils/binutils-2.47 154ab23b60070e8f27013c22977f1129425d67d1e8acd6e13010e617811e4cff
fetch gcc/gcc-16.2.0/gcc-16.2.0 e6738e29597f733270731aa90600f37ffdc045079dfc27ec7e8192cc81085c3e
build() (
    local src=$1 name=$2
    shift 2
    mkdir -p "$work/$name"
    cd "$work/$name"
    if test -e installed; then exit 0; fi
    echo "$(date -u -Iseconds) $name"
    if ! test -f Makefile; then
        "$work/$src/configure" --prefix="$prefix" --disable-multilib --disable-nls "$@" >configure.log 2>&1
    fi
    make -j"$jobs" >make.log 2>&1
    make -j1 install >install.log 2>&1
    touch installed
)
bin=(--disable-werror --disable-gdb --disable-sim --enable-deterministic-archives)
gcc=(--disable-bootstrap --enable-languages=c,c++ --enable-threads=posix --enable-shared --with-system-zlib --disable-libstdcxx-pch)
build binutils-2.47 host-bin "${bin[@]}"
build gcc-16.2.0 host-gcc "${gcc[@]}" --with-as="$prefix/bin/as" --with-ld="$prefix/bin/ld"
"$prefix/bin/gcc" -dumpfullversion
"$prefix/bin/g++" -dumpfullversion
"$prefix/bin/ld" -v
sysroot=$(python3 -B "$here/sysroot.py")
target=aarch64-linux-gnu
export PATH=$prefix/bin:/usr/bin:/bin CC=$prefix/bin/gcc CXX=$prefix/bin/g++
export LD_LIBRARY_PATH=$prefix/lib64:$prefix/lib
cross=(--target="$target" --with-sysroot="$sysroot" --enable-multiarch)
build binutils-2.47 arm64-bin "${bin[@]}" "${cross[@]}"
build gcc-16.2.0 arm64-gcc "${gcc[@]}" "${cross[@]}" --with-arch=armv8-a --with-tune=cortex-a53 \
    --with-as="$prefix/bin/$target-as" --with-ld="$prefix/bin/$target-ld"
test "$("$prefix/bin/$target-gcc" -print-sysroot)" = "$sysroot"
"$prefix/bin/$target-g++" -dumpfullversion
"$prefix/bin/$target-ld" -v
