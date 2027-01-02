# Windows/WSL workspace and retained hardware archive

P17.0 consolidated the authoring workspace on 2027-01-02. This page records the
layout and recovery-relevant assets; it does not replace
[`build-linux.md`](build-linux.md), [`build-uboot.md`](build-uboot.md) or
[`native.md`](native.md).

## Windows layout

The project root is `D:\Project\EAIDK310`. The official repository remains at
`github\EAIDK-310`; no long-lived development branch was created.

```text
EAIDK310/
  github/EAIDK-310/        official source, tracked documentation and tests
  hardware/measurements/  sanitized/internal measurement archives (local-only)
  P12/ P13/ P14/ P15/ P16/ historical stage reports and selected evidence
  logs/                    retained forensic snapshots (not published)
  tools/ vendor/           local authoring scripts and tools (not build inputs)
  artifacts/               selected local-only hardware/backup experiments
  begonia-public/          separate nested project; left untouched
```

Large duplicate artifacts were removed only after verifying their identity
against the published GitHub Releases:

- `logs/p10` image, kernel staging and raw dumps (~1.98 GB): retired Rescue TF
  and duplicate kernel staging. Small zram JSON/text measurements and the
  helper source were copied to `hardware/measurements/p10-zram` first. Raw
  flash-backup images were not moved into the archive.
- `P12/release-readback` (~210 MB): the same 20 assets as published
  `v2026.12.28`, confirmed by Release API names and sizes.
- `release` (~113 MB): duplicate `v2026.10.07` and `v2026.10.06` archives and
  the old `6.18.55` candidate; all archived upstream on GitHub.
- `P14/candidate-5c184ad`: obsolete native 0.1.0 candidate, superseded by the
  formal 1.0.0 release.
- `u-boot-eaidk310`: obsolete early Wi-Fi-handoff copies; the tracked
  `bootloader/u-boot-eaidk310` remains authoritative.

Measured cleanup snapshot: `2,621,950,178` bytes / 8,847 files before and
`310,593,551` bytes / 6,001 files after, a reduction of `2,311,356,627` bytes.
The P17 report and this documentation are subsequently added to the official
repository and are not part of that before/after snapshot.

## WSL build environment

Ubuntu-24.04, user `Fog`. Keep these pinned inputs:

```text
/home/Fog/eaidk310/toolchains/gnu-16.2.0-2.47
/home/Fog/eaidk310/sysroots/trixie-arm64-76bbca75e877f43f
/home/Fog/eaidk310/cache
```

The P17.0 cleanup removed only the historical project trees
`/home/Fog/eaidk310-kernel` and `/home/Fog/eaidk-p12` after copying their DTS,
config and kernel-baseline text to Windows `hardware/measurements`, plus named
`/tmp/eaidk-wd-*`, `/tmp/eaidk-img-Gdvq3s` and `/tmp/p16-*.log` files. The
3.93 GiB pinned toolchain/sysroot tree was not removed. Other projects'
`p43work`, `builds`, `/root/p8-*`, `/root/work` and unrelated caches were not
touched.

Toolchain smoke verification after cleanup used GCC/G++ 16.2.0, GNU ld 2.47,
C23 and C++23, both cross-compiled to AArch64 ELF and executed with the Debian
Trixie ARM64 sysroot under `qemu-aarch64-static`. CMake 3.28.3, Ninja 1.11.1,
Ubuntu GCC 13.3 and Git 2.43.0 were also available. This is a compiler/sysroot
smoke test, not a new claim about board hardware.

## Archive and publication policy

The source model remains `source-lock` plus patches; upstream kernel/U-Boot/GCC
trees are not committed. Public hardware-facing material is indexed in
[`hardware/README.md`](../hardware/README.md). Measurements, raw flash
fragments and vendor PDFs are not automatically publishable. Existing Tags,
Releases, historical stage reports and unrelated project directories are
preserved.
