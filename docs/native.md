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

Native Utilities 1.0.0 produces an inactive staging package named
`eaidk-native`, with versioned release files `eaidk-native_1.0.0_arm64.deb`
and `eaidk-native_1.0.0_arm64.tar.zst`. Both formats carry the same
`usr/local` layout under `/opt/eaidk-native`. `bin/eaidk` dispatches by subcommand or by
five `sbin/eaidk-*` symlinks. `sbin/eaidk-trial-feed` and
`sbin/eaidk-versions` are independent executables.
The package does not activate units, replace commands or migrate state.
Both formats also install `/usr/share/doc/eaidk-native/copyright`
with the repository license and the locked JSON header package's notices.
This is not a corresponding-source archive. Distribute the matching source
and build inputs with any binary release; CI artifacts are test candidates.
`build.json` records revision, flags, hashes and links; `runtime.json` lists
shared libraries and feature-specific tools. Debug files are separate.
Checksums detect corruption; verify provenance independently before use.

For a disposable layout test, never set `DESTDIR` to a system root:

```bash
export DESTDIR="$(mktemp -d)"
make native-install-staging && make native-uninstall-staging && rmdir "$DESTDIR"
unset DESTDIR
```

## Offline version recovery (candidate builds)

Use a dedicated absolute store with trusted ownership and no group or world
write access along the path. Obtain the main ELF SHA256 from an independently
authenticated source. A digest alone does not prove origin or boot health.
Run the helper from a known-good runtime, not via the selected executable.

| `eaidk-versions STORE …` | Effect |
| --- | --- |
| `list` / `check` | Show selected and installed digests / validate link and retained slots |
| `install SOURCE SHA256` / `verify SHA256` | Copy a main ELF into a digest slot / verify that slot |
| `activate SHA256` | Persist the selection, then atomically switch `STORE/eaidk` |
| `repair CURRENT_SHA256` | Rebuild a missing or stale link after an interrupted activation |
| `rollback PREVIOUS_SHA256` | Select the verified previous slot; the failed slot is not a fallback |
| `remove SHA256` | Remove an inactive slot only |

Restore a second known-good version after rollback. If the selection record
itself fails validation, stop and recover from authenticated media. The helper
does not repair shared libraries, change system links, activate a feeder or
modify kernel OTA state.

## Production layout on the reference board

The reference board has used the native version store since 2027-01-02.
`/usr/local/sbin/eaidk-versions` is the standalone root-owned helper, not a
symlink to the selected program. `/opt/eaidk-native-versions` holds a
content-addressed slot for the active Full ELF and the previous known-good
Full ELF; the `eaidk` selector and the `/usr/local/bin/eaidk`,
`/usr/local/sbin/eaidk-{health,bootstate,ota,wg,rescue}` entries resolve
through it. The feeder and helper are separate ELF files. Only root may
activate, roll back or repair the store. A rollback is local to the userspace
manager and does not alter the running kernel, RAW state or feeder selection;
keep the matching feeder layout when moving between generations.

On the reference board, an actual store rollback and forward activation were
followed by a live missing-selector test: the production command failed while
the helper remained runnable and `repair` restored the verified current slot.
These checks cover userspace activation recovery, not storage corruption or
recovery of a damaged selection record. Keep both slots and the independent
helper until a replacement has been verified on the board.

## On-device validation

The reference board was switched to **Native Utilities 1.0.0 Full**, build
`eaed2abae6cccf98b3882ebd01953f9b747b4e8a`, on 2027-01-02. Its activation
survived a controlled ordinary reboot. An actual rollback to the previous
Full 0.1.0 slot and forward activation back to 1.0.0 both succeeded. These
SHA256 values identify the installed store slots and tools, not arbitrary
rebuilds:

```text
0063fb56d85bb54f46a0eb07a2325e57c0d610843330ad1cdf90ae0ef334755b  eaidk (current slot, 1.0.0)
890caae0481bdcee8d227a490e8401c316da4bb2353451bc2b9b93de9d20f083  eaidk (previous slot, 0.1.0 Full)
00c39936aca52fc9a527a4b18614632993db460a7c4dd38e8b40c2d06a498de8  eaidk-trial-feed
d34af8a6ff952d669f4bddfab3fd36c20b8f611a9e085bd8a667ad4708385244  eaidk-versions
```

The feeder and versions helper are byte-identical to the independently
installed production copies; the helper is not selected by the multicall
store. The obsolete `3478ab8e…` slot and earlier native build were pruned
after the 1.0.0 deployment, leaving the active and prior known-good Full
multicall slots only. Revisions and hashes are evidence of the built files;
check the actual selected path before any rollback.

The native dispatcher serves health, bootstate, rescue, WG and OTA. The
policy timer uses `eaidk-wg policy guard` through a service override. Check
the effective ExecStart, not just the base unit. Keep the previous programs
and unit configuration together; never switch back mid-transaction.

```bash
eaidk version --json
sudo /usr/local/sbin/eaidk-ota --backend raw --json status
sudo /usr/local/sbin/eaidk-ota --json history
sudo /usr/local/sbin/eaidk-ota --json inventory
sudo /usr/local/sbin/eaidk-ota --json audit
sudo /usr/local/sbin/eaidk-health boot --json
```

New state and history files are private (root, mode 0600), even when the
previous snapshot was 0644. Without access these OTA queries can exit 1;
`ota.present=false` in health means no visible state, not proof of absence.
Run monitors with appropriate existing privileges. Do not loosen file modes
or grant unrestricted sudo. Reading state is not local boot authorization.

On 6.18.71-eaidk310-wifi3 the known-good path verified the pinned original
bundle and installed files without replacing the kernel. The trial marker,
RAW changes and actual feeder ownership of watchdog0 distinguished this
boot from stable. Local console authorization was renewed for commit.
The watchdog was inactive after commit and after the following normal boot.
This does not validate TF recovery writes, a different kernel upgrade,
power loss or deliberate hardware faults. Never start the feeder as a probe.

## Compatibility and test boundaries

| Entry | Scope |
| --- | --- |
| `eaidk health` | System, boot, storage, USB, network and WireGuard views |
| `eaidk bootstate` | C23 RAW ABI v1, redundant 512-byte records, no filesystem backend |
| `eaidk rescue` | Recovery volumes, GPT, filesystems, offline menu, kernel and pinned restore windows |
| `eaidk ota` | Bundle and module checks, local authorization, trial, commit, rollback and retirement |
| `eaidk wg` | P13 strict TLS, policy, NAT, diagnostics and guard; MTU 1280, 15 s timer, 2/3 failure thresholds, 90 s cooldown |
| `eaidk-trial-feed` | Independent C23 watchdog lifecycle, libc and zlib only |

Rescue omits OTA and WG applets. The executables do not wrap legacy scripts.
Python and Shell remain build/test dependencies; feature-specific external
services and commands may have their own interpreter requirements. The
shipped package uses the non-activating staging layout, so extraction alone
is **not** a production upgrade or activation. Check CLI, JSON and exit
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
