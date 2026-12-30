# Native system utilities: build, test and inspect

The candidate targets Debian 13 AArch64 (Cortex-A53). Build as an ordinary
user from a clean checkout on ext4, including under WSL2 Ubuntu 24.04.
Keep both checkout and build tree off Windows-mounted drives. Install the
[isolated GNU SDK](../tools/toolchain/README.md) first. Do not export the
cross environment globally: the build scripts select it per target.

```bash
sudo apt-get install --no-install-recommends libssl-dev libzstd-dev zstd kmod fdisk e2fsprogs clang-tidy-18 cppcheck
export EAIDK_HOME="$HOME/eaidk310"
make native-host       # Development + host tests
make native-arm64      # Full + QEMU + runtime ABI gates
make native-rescue     # Rescue + QEMU + runtime ABI gates
make native-test       # all three above
make native-sanitize   # separate host ASan, UBSan and leak checks
make native-verify     # native-test, sanitizer and static analysis
make native-package    # Full, verified package, no activation
```

CMake generates Ninja builds in `$EAIDK_HOME/build/native`. Use an empty
`PACKAGE_DIR` path that does not yet exist if rebuilding the same revision;
the parent must already exist. Otherwise the output is `candidate-<git-sha>`
under that build directory. The package step requires clean native and SDK
sources. `make test` and `make verify` remain separate repository checks.

## Inspect without installing

```bash
out="$EAIDK_HOME/build/native"
pkg="$out/candidate-$(git rev-parse HEAD)"
(cd "$pkg" && sha256sum --strict -c SHA256SUMS && dpkg-deb -c ./*.deb)
(
  source tools/toolchain/env.sh
  qemu-aarch64-static -cpu cortex-a53 -L "$EAIDK_SYSROOT" "$out/arm64-Full/eaidk" version --json
  qemu-aarch64-static -cpu cortex-a53 -L "$EAIDK_SYSROOT" "$out/arm64-Full/eaidk" list
)
```

The tar.zst and arm64 deb carry the same `usr/local` layout under
`/opt/eaidk-native-candidate`. `bin/eaidk` dispatches by subcommand or by
five `sbin/eaidk-*` symlinks. `sbin/eaidk-trial-feed` is a separate ELF.
The package does not activate units, replace commands or migrate state.
`build.json` records revision, flags, hashes and links; `runtime.json` lists
shared libraries and feature-specific tools. Debug files are separate.
Checksums detect corruption; verify provenance independently before use.

For a disposable layout test, never set `DESTDIR` to a system root:

```bash
export DESTDIR="$(mktemp -d)"
make native-install-staging && make native-uninstall-staging && rmdir "$DESTDIR"
unset DESTDIR
```

## Compatibility and test boundaries

| Entry | Scope |
| --- | --- |
| `eaidk health` | System, boot, storage, USB, network and WireGuard views |
| `eaidk bootstate` | C23 RAW ABI v1, redundant 512-byte records, no filesystem backend |
| `eaidk rescue` | TF-only recovery, GPT, filesystems, offline menu, kernel and pinned restore windows |
| `eaidk ota` | Bundle and module checks, local authorization, trial, commit, rollback and retirement |
| `eaidk wg` | P13 strict TLS, policy, NAT, diagnostics and guard; MTU 1280, 15 s timer, 2/3 failure thresholds, 90 s cooldown |
| `eaidk-trial-feed` | Independent C23 watchdog lifecycle, libc and zlib only |

Rescue omits OTA and WG applets. The executables do not wrap legacy scripts.
Python and Shell remain build/test dependencies; feature-specific external
services and commands may have their own interpreter requirements. The
candidate is **not** a drop-in production upgrade. Check CLI, JSON and exit
codes against consumers, especially stricter rejection paths. Review trusted
root ownership of OTA state, revalidation of legacy staged bundles, matching
feeder and unit paths, and WG alias identity before any separately authorized
board trial. Never run both managers against the same live state.

[CI](../.github/workflows/native.yml) builds and tests on Ubuntu, then checks
the downloaded candidate in a second job. Tests use synthetic RAW images,
mock watchdogs and OTA fault injection including partial writes, sync errors
and interrupted transactions. Additional [offline fixtures](../native/tests/)
cover U-Boot sandbox differential checks, isolated network namespaces,
TLS negatives and temporary recovery images. Privileged fixtures belong on
disposable Linux hosts only. QEMU user mode alone is not an isolation boundary
and does not validate actual watchdog timing, power loss or board performance.
