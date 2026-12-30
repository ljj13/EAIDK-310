# Isolated GNU toolchain (opt-in)

Build on Ubuntu 24.04 amd64, as an unprivileged user on ext4. Allow at least
16 GiB free for compilers alone. No `update-alternatives` or distro GCC
replacement. For CI use `uses: ./.github/actions/gnu-arm64` after checkout
on a clean Ubuntu runner. The action sets only `EAIDK_HOME` for later steps.

```bash
sudo apt-get install --no-install-recommends build-essential flex bison texinfo \
  libgmp-dev libmpfr-dev libmpc-dev libisl-dev zlib1g-dev curl python3 xz-utils \
  qemu-user-static ninja-build cmake
export EAIDK_HOME=$HOME/eaidk310
JOBS=8 bash tools/toolchain/build-gnu.sh
bash tools/toolchain/probe.sh
```

The installer pins GCC 16.2.0 and binutils 2.47 release tarballs by SHA256
(cross-checked against GCC and Sourceware SHA512 release lists). That exact
binutils release identifies itself as `2.47.20260726`. Use `GNU_MIRROR` and
`DEBIAN_MIRROR` only for equivalent HTTPS mirrors. Debian files are locked
from trixie 13.8 main arm64, 2026-11-21 Packages.xz SHA256
`5b9a010e6730e4019e90fcb81c92ad59f061955890d691b7d111637d3f8d3dab`.
No package maintainer scripts run during sysroot extraction. The host OS
and bootstrap dependencies are not a hermetic distribution snapshot.
Use a new empty `EAIDK_HOME` for clean builds or after changes to configure
options. Do not relocate the installed tree: GCC embeds absolute paths.

```bash
(
  source tools/toolchain/env.sh
  out="$EAIDK_HOME/build/probes/example"
  "$CXX" -std=c++23 "${EAIDK_CXXFLAGS[@]}" "${EAIDK_LDFLAGS[@]}" \
      tools/toolchain/probe.cpp -o "$out"
  python3 tools/toolchain/check-abi.py "$EAIDK_SYSROOT" "$out"
)
```

The C++ front end is GCC 16 but **both** headers and linked libstdc++ must
come from Debian 13's GCC 14.2 packages for target userspace. Direct G++ defaults can import
`GLIBCXX_3.4.36`, absent on the board. Probe tests include that rejection.
The ELF check tests strong imports against the transitive library set, not
every possible runtime code path. Execute tests with QEMU as well. Never
source the cross environment globally or assume `sudo` preserves PATH or
LD_LIBRARY_PATH. Do not pass userspace flags to Linux or U-Boot. This
toolchain is the default for [native utilities](../../docs/native.md), not
a replacement for the historical kernel profile. The release engine accepts
an explicit `--toolchain-profile gnu16`; keep upstream language flags intact.
