#!/usr/bin/env bash
# Source inside a build subshell. Host utilities must not use ARM64 binutils.
_eaidk_prefix=${EAIDK_HOME:-$HOME/eaidk310}/toolchains/gnu-16.2.0-2.47
export PATH=$_eaidk_prefix/bin:/usr/bin:/bin
export LD_LIBRARY_PATH=$_eaidk_prefix/lib64:$_eaidk_prefix/lib
export HOSTCC=$_eaidk_prefix/bin/gcc HOSTCXX=$_eaidk_prefix/bin/g++
export CROSS_COMPILE=$_eaidk_prefix/bin/aarch64-linux-gnu-
export CC=${CROSS_COMPILE}gcc CXX=${CROSS_COMPILE}g++
export AR=${CROSS_COMPILE}ar AS=${CROSS_COMPILE}as LD=${CROSS_COMPILE}ld NM=${CROSS_COMPILE}nm
export OBJCOPY=${CROSS_COMPILE}objcopy OBJDUMP=${CROSS_COMPILE}objdump
export STRIP=${CROSS_COMPILE}strip READELF=${CROSS_COMPILE}readelf
# Userspace only. Do not export CXXFLAGS/LDFLAGS to Kbuild or host tools.
EAIDK_SYSROOT=$("$CC" -print-sysroot)
export EAIDK_SYSROOT
EAIDK_CXXFLAGS=(-nostdinc++ -isystem "$EAIDK_SYSROOT/usr/include/c++/14"
    -isystem "$EAIDK_SYSROOT/usr/include/aarch64-linux-gnu/c++/14"
    -isystem "$EAIDK_SYSROOT/usr/include/c++/14/backward")
EAIDK_LDFLAGS=(-L"$EAIDK_SYSROOT/usr/lib/aarch64-linux-gnu"
    -Wl,-rpath-link,"$EAIDK_SYSROOT/usr/lib/aarch64-linux-gnu"
    -L"$EAIDK_SYSROOT/usr/lib/gcc/aarch64-linux-gnu/14")
unset _eaidk_prefix
