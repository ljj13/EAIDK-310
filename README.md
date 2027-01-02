# EAIDK-310 — Mainline Linux & Fail-safe Kernel OTA

| | |
| --- | --- |
| Board | OpenAILab EAIDK-310 · Rockchip RK3328 · 1 GiB · HBD08G 8 GiB eMMC |
| CPU / OS | 4 × Cortex-A53 · Debian 13 ARM64 |
| **Stable kernel** | **6.18.71-eaidk310-wifi3** (Linux 6.18 LTS, extlinux default) |
| Remote access | WireGuard over WSS (strict TLS) · Tailscale · SSH |
| Previous known-good | 6.18.55-eaidk310-wifi3 |
| Rescue | 6.12.108-eaidk310-zramfix1 |
| Historical | 6.12.111-eaidk310-zramfix1 (source/release archive) |
| Bootloader | U-Boot 2024.07-rc1 **failsafe-raw** (raw dual-copy bootstate + trial watchdog) |
| Only supported OTA bootstate backend | **RAW_REDUNDANT**, ABI v1 |
| Hang recovery | DesignWare hardware watchdog (28.6 s) armed on candidate trials only |
| Kernel OTA | RAW trial and recovery; local authorization required for boot mutations |

Published binaries: [GitHub Releases](https://github.com/ljj13/EAIDK-310/releases).
Match the **full** kernel release: the v2026.10.07 zramfix1 bundle is not
the wifi3 fallback. The unchanged U-Boot assets are in
[v2026.10.06](https://github.com/ljj13/EAIDK-310/releases/tag/v2026.10.06).

## Native system utilities: production deployment

[`native/`](native/) implements a BusyBox-style multicall program, not a
BusyBox fork. Five C++23 applets share a C23 RAW-only bootstate library;
the C23 trial watchdog feeder is a separate executable. The reference board
runs **Native Utilities 1.0.0 Full**, built from
`eaed2abae6cccf98b3882ebd01953f9b747b4e8a` with GCC 16.2.0 for Cortex-A53.
The active multicall ELF has SHA256
`0063fb56d85bb54f46a0eb07a2325e57c0d610843330ad1cdf90ae0ef334755b`.
Its activation survived a controlled ordinary reboot. The retired Python
and shell management implementations are not on the board anymore.

The production `/opt/eaidk-native-versions` store holds the current and
previous native builds. The independent `/usr/local/sbin/eaidk-versions`
helper checks, switches, repairs and prunes that store without invoking a
damaged `eaidk` binary. On the live board, rollback from 1.0.0 to the previous
Full 0.1.0 build `890caae0481bdcee8d227a490e8401c316da4bb2353451bc2b9b93de9d20f083`
ran the older binary successfully; forward activation restored 1.0.0, and
the store integrity check passed. Repair of a live broken activation link
was verified on the board in the preceding rollout. The separately packaged feeder is preserved for fallback, but
`eaidk-versions` does not switch it. **CI uploads inactive candidates; it
does not automatically deploy them.**
Use [privileged read-only checks](docs/native.md#on-device-validation) for OTA state.

See [Native build and test guide](docs/native.md) for the pinned GNU16 AArch64
toolchain, CMake/Ninja, Cortex-A53 QEMU, fault injection and package layout.
The local Windows/WSL layout, retained hardware measurements and toolchain
recovery inputs are indexed in [workspace retention](docs/workspace.md);
[`hardware/`](hardware/) indexes published board experiments and distinguishes
them from local-only schematic and telemetry material.
[Native utilities CI](https://github.com/ljj13/EAIDK-310/actions/workflows/native.yml)
publishes inactive candidates, not kernel releases or evidence of board trials.
The clearly marked experimental
[v2027.01.02 pre-release](https://github.com/ljj13/EAIDK-310/releases/tag/v2027.01.02)
remains an immutable historical 0.1.0 RC1 candidate built from `d7bbe4c`.
The formal **v2027.01.02.1** release carries the board-activated
Native Utilities 1.0.0 ARM64 packages, debug symbols, build/runtime metadata,
source and checksums. The release does not turn unverified hardware paths into
production guarantees; see [Releases](docs/releases.md) for scope.

The experimental Rescue TF build and distribution path is retired. The
protected eMMC **6.12.108** rescue kernel, its boot files, the native
`eaidk rescue` applet and the previous native slot/feeder fallback remain.
Historical TF images are not rebuilt or republished; see
[Rescue strategy](docs/rescue-tf.md).

### Cortex-A53 measurements

Historical recorded end-to-end warm-start measurements in ms on the production Cortex-A53
board, comparing the earlier `5e90c83` and `519caef` binaries side by side
in alternating order (two warm-ups per command; 30 runs for light commands,
15 for `wg status`/`wg cert-status`, 7 for OTA inventory/audit). Every sample
exited successfully; CPU and peak RSS are child measurements from
fork/`wait4`. This is the complete recorded table, including noise and
small regressions—not a claim that every command became faster.

| Command | n | Old median | New median | Old P95 | New P95 | CPU old → new | Peak RSS KiB old → new |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `version --json` | 30 | 31.247 | 31.603 | 32.447 | 32.974 | 27.654 → 28.490 | 8208 → 8208 |
| `health --json status` | 30 | 140.639 | 102.009 | 149.551 | 110.401 | 123.992 → 86.196 | 8228 → 8228 |
| `bootstate inspect strict` | 30 | 32.276 | 33.134 | 36.355 | 34.582 | 29.517 → 29.497 | 8252 → 8252 |
| `ota --json status` | 30 | 34.283 | 35.067 | 35.364 | 37.501 | 30.901 → 31.592 | 8276 → 8276 |
| `wg cert-status` | 15 | 196.281 | 197.333 | 631.566 | 246.213 | 69.297 → 68.637 | 10772 → 10776 |
| `wg status` | 15 | 711.787 | 394.146 | 756.798 | 413.018 | 573.319 → 330.019 | 8852 → 8792 |
| `ota --json inventory` | 7 | 1245.648 | 724.648 | 1258.029 | 727.856 | 1240.317 → 720.226 | 10128 → 10252 |
| `ota --json audit` | 7 | 1247.120 | 731.580 | 1261.293 | 737.399 | 1240.661 → 725.486 | 10188 → 10244 |

The measured gains are concentrated where the hot paths changed:
`wg status` median falls 44.6% (P95 45.4%) and its child CPU time 42.4%;
`ota inventory` and `ota audit` drop 41.8% and 41.3% in median wall time;
`health status --json` drops 27.5%. Peak RSS for `wg status` changes only
8,852 → 8,792 KiB (about 60 KiB lower), and OTA inventory/audit peak RSS is
slightly higher (124/56 KiB). The production multicall ELF is 987,408 bytes
versus 1,191,936 bytes, but the separately packaged feeder (67,752 bytes)
and versions helper (67,936 bytes) are additional files; this is not a
claim of net deployment-size reduction. These measurements do not cover
power-loss durability or hardware OTA recovery.

## OTA flow

```text
verify bundle (22 checks, manifest-exhaustive)
  -> stage (atomic, SHA-pinned)
  -> install Image / uInitrd / DTB        (versioned files in /boot)
  -> install /lib/modules/<release>       (atomic tree + modules.dep check)
  -> arm RAW_REDUNDANT                    (bootstate A/B, CRC32, sequence)
  -> reboot
  -> trial boot: hardware watchdog armed, bootcount incremented
  -> health (critical boot + remote/network layers)
  -> commit  (promote extlinux default, then clear trial for a new kernel)
  -> ordinary reboot and audit before retiring obsolete releases
```

Failure handling:

```text
candidate panic / hang / userspace failure
  -> hardware watchdog reset (or panic reset)
  -> bootcount exceeds bootlimit
  -> altbootcmd -> extlinux DEFAULT (old stable before menu promotion)
  -> network + Tailscale come back automatically
```

Rollback state lives in two CRC32-protected 512-byte records on audited
raw eMMC sectors (LBA 0x6400/0x7800) plus a diagnostic breadcrumb sector
(LBA 0x6C00) — no dependency on any filesystem or U-Boot environment.
An identity failure, read error, no valid copy or conflicting equal sequences
prevents a trial. One valid copy still counts, even if it is an older armed
record. See [selection and recovery](tests/reference/legacy-ota/README.md#bootstate-layout).
The ext4 bootcount backend is **RETIRED**; U-Boot still reads `/boot` on ext4.

## Real-board validation

On 2026-12-28 the 6.18.71 wifi3 bundle passed a watched trial, health,
commit and a separate normal boot. Ethernet, SSH, Tailscale, WireGuard
over wstunnel, IPv4 NAT and native IPv6 recovered. The old 6.18.54
installation was retired only after that boot. Rescue files are under
`/boot/rescue/6.12.108-eaidk310-zramfix1/`; `/boot/dtb` no longer points
into the retired 6.8.4 package. This was not a rescue boot test.

Historical validation across releases (faults not reinjected on 6.18.71):

* normal 6.18 stable boot (unarmed, serial-verified, no trial marker)
* candidate boot path (cmdline trial marker proves sysboot of
  `extlinux-candidate.conf`)
* pre-handoff failure fallback (missing kernel image -> same-boot stable)
* kernel panic rollback (panic + reset -> bootcount exceeds limit ->
  previous known-good)
* true no-feed hang -> DesignWare watchdog reset -> raw rollback
* normal trial NOT killed by the watchdog
* RAW dual-copy rollback across a 4-day power-off window
* Tailscale auto recovery after every reboot cycle
* remote 6.18.54 OTA performed end to end
* /lib/modules persistent install (the first-attempt incident and fix)

Run `make test verify` for repository checks. Hardware and materialized
source checks have separate prerequisites; skips are not passes.

## Repository layout

```text
kernel/       common/wifi3-v1 templates, versioned config, DTS, metadata,
              source locks and frozen historical build trees
bootloader/   U-Boot v2024.07-rc1 pipeline: source lock, patches
              0001-0004 (board DTS, stable fallback env, raw dual-copy
              bootstate driver, armed-only trial watchdog), audits
custom-src/   human-readable mirror of the project-owned C/DTS sources
              (byte-exact vs the patch stack; see below)
native/       multicall utilities, RAW library, feeder and offline tests
tests/reference/legacy-ota/  legacy reference tools, differential tests and runbooks
hardware/     board hardware notes (ST7789 display experiment)
tools/        eMMC backup/flash libs, serial capture, U-Boot packaging
tests/        release/publication gates
docs/         build, recovery and status documentation
evidence/     machine-readable acceptance records
rescue/       historical release-asset verifier (no TF image builder)
```

Historical releases and per-release metadata live on
[GitHub Releases](https://github.com/ljj13/EAIDK-310/releases)
(see [docs/releases.md](docs/releases.md)).

## Custom board source

This repository deliberately does **not** vendor the full upstream
Linux/U-Boot source.  Upstream trees are pinned by `source-lock.json`
and applied as a patch stack; this keeps upstream code separate from
EAIDK-310-specific work while making the board-specific implementation
directly reviewable in [`custom-src/`](custom-src/README.md):

* U-Boot raw dual-copy bootstate driver:
  [`bootcount_eaidk310_raw.c`](custom-src/u-boot/drivers/bootcount/bootcount_eaidk310_raw.c)
* U-Boot EAIDK-310 board DTS/defconfigs: [`custom-src/u-boot/`](custom-src/u-boot/)
* Linux board device tree:
  [`rk3328-eaidk-310.dts`](custom-src/linux/arch/arm64/boot/dts/rockchip/rk3328-eaidk-310.dts)

Every mirrored file is byte-identical to the content produced by applying
the production patch stack to the pinned upstream commit;
`tools/verify_custom_source.py --check` (part of `make verify`) enforces
this, and [docs/CUSTOM-SOURCE-INVENTORY.md](docs/CUSTOM-SOURCE-INVENTORY.md)
classifies every file the patches touch.  Files this project only modifies
upstream (Kconfig, Makefiles, watchdog glue) stay patch-only and are listed
in the inventory.

## Release engineering

`./tools/release-kernel.sh <version>` drives the reproducible release
pipeline: source authentication against `source-lock.json`, isolated
materialization, patch application, config gates, kernel build, initramfs
(per-run rootfs snapshot — no shared chroot), deterministic packaging,
Tier-2 artifact acceptance and release manifests, ending at
`READY_FOR_BOARD_TRIAL`.  Board OTA and stable promotion stay separate,
explicitly approved steps.  See
[docs/release-pipeline.md](docs/release-pipeline.md) and the workspace model
in [docs/P7-BUILD-PIPELINE-AUDIT.md](docs/P7-BUILD-PIPELINE-AUDIT.md).

## Quick start

* With the [SDK and prerequisites](docs/native.md), run `make native-verify` then `make native-package` from a Linux ext4 checkout.
* Build [6.18.71 wifi3](kernel/linux-6.18.71-eaidk310-wifi3/): `sudo python3 tools/release-kernel.py 6.18.71-eaidk310-wifi3` on a provisioned Linux host
* Retired Python oracle (tests only, not production): [legacy-ota reference](tests/reference/legacy-ota/README.md)
* U-Boot failsafe-raw build and patch stack: [bootloader/u-boot-eaidk310/](bootloader/u-boot-eaidk310/)
* Recovery models: [docs/emmc-recovery.md](docs/emmc-recovery.md),
  [docs/rescue-tf.md](docs/rescue-tf.md)

## Safety boundary

Automated builds stop at candidate artifacts. Kernel OTA never touches the bootloader
chain.  U-Boot, idbloader, BL31/ATF, the GPT and the raw bootstate
layout ABI are separate high-risk infrastructure: changing them requires
an independent review, on-site serial access and a written
backup/recovery procedure (see [recovery boundaries](docs/emmc-recovery.md)).

## Hardware status (6.18.71)

| Feature | Evidence / limitation |
| --- | --- |
| eMMC, Ethernet, zram (LZ4), remote access | Verified on the reference board |
| Trial watchdog | Handoff verified historically; native feeder deployed; no new physical feeder-stop test on this build |
| CYW43455 Wi-Fi / Bluetooth | Unresolved hardware issue; wifi3 denotes SDIO 1-bit and power sequencing changes, not working radio support |
| USB3 / UAS | External data path unverified |
| Native rescue TF | Retired; no current builder or published image. eMMC rescue kernel and native recovery remain |
| HDMI, audio, GPU, battery-backed RTC, ST7789 | Not qualified on this kernel |

## Incident note

The first remote 6.18 OTA attempt went offline because the OTA installer
omitted `/lib/modules/<release>`.  The Linux 6.18 kernel, DTB and
initramfs were **not** the cause; `install-candidate` now installs the
module tree atomically as part of every OTA.  Full evidence: the
`release-evidence` asset of release v2026.10.06.
