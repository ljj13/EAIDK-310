# Releases

The single source of truth for releases is
[GitHub Releases](https://github.com/ljj13/EAIDK-310/releases).  This
repository no longer tracks per-release metadata directories.

## Board-validated kernel

**6.18.71-eaidk310-wifi3** — trial and normal boot verified 2026-12-28.
Bundle SHA256: `fa55a65bc64d16ca6e60539ed51d5a22fef71efb530c69195cd4ffde4ae988dc`.
Previous is 6.18.55 **wifi3**, not the older zramfix1 release below.
The unchanged failsafe-raw assets remain in v2026.10.06. Daily Actions
artifacts are candidates, not replacements for this tested bundle.

## Native utilities — 1.0.0 production release

**v2027.01.02.1** is the formal production release of **Native Utilities
1.0.0**, built from `eaed2abae6cccf98b3882ebd01953f9b747b4e8a` and activated
on the EAIDK-310 reference board. It includes the ARM64 Debian package
(`1.0.0+git1798882088.eaed2abae6cc`), ARM64 tar.zst, separate main/versions/
feeder debug symbols, build/runtime metadata, corresponding source and
checksums. The active multicall ELF is
`0063fb56d85bb54f46a0eb07a2325e57c0d610843330ad1cdf90ae0ef334755b`;
the helper and feeder are unchanged. The release is inactive to install: it
does not overwrite the board's version store or alter kernel, RAW state,
U-Boot or units automatically. The board-validated kernel assets remain in
the releases below. Formal release artifacts are verified separately from
the immutable RC below.

## Native utilities — experimental pre-release (historical)

**v2027.01.02** is an experimental pre-release of **Native Utilities 0.1.0
RC1**, not a production promotion to 1.0.0. It is built and tested in CI from
`d7bbe4c0189cb16c97ce347985303431a71e53e4` and attaches ten assets: an ARM64
`.deb`, an ARM64 tar.zst, separate main/versions/feeder debug symbols,
build/runtime metadata, a generated source archive, validation notes and
`SHA256SUMS`.

The CI-built main ELF is a distinct build from the `519caef` binary deployed
in production, so the pre-release is not represented as that deployed
binary's identity. The independently shipped versions helper
(`d34af8a6…`) and trial feeder (`00c39936…`) match the deployed hashes. The
release contains no new kernel, U-Boot, Rescue TF image or claim of physical
OTA/watchdog validation. The board-validated kernel and unchanged
failsafe-raw assets remain the earlier releases described below. GitHub's
asset digests, all ten downloads and their SHA256SUMS were read back and
verified; this does not turn the candidate into production-qualified
software.

## Historical

**v2026.10.07** — Linux 6.18.55-eaidk310-zramfix1 stable
(promoted after true-hang watchdog rollback validation; candidate-1's
trial failure was trial-infrastructure, not a kernel regression — see
evidence/current/linux-6.18.55-promotion.json).  Assets: kernel OTA
bundle, manifests, build environment, draft notes and checksums.

**v2026.10.06** — Linux 6.18.54-eaidk310-zramfix1 stable + fail-safe
kernel OTA infrastructure (failsafe-raw U-Boot, raw dual-copy bootstate,
trial watchdog, verified OTA tooling).  Assets: kernel OTA bundle,
flash-ready U-Boot region image, bare payload, build metadata, sanitized
release evidence.

**v2026.09.05** — Linux 6.12.108-eaidk310-zramfix1 rescue toolkit
(includes the 6.8.4 factory image as a binary recovery baseline).

All binaries and evidence for historical releases remain on their respective
GitHub Release pages; they are preserved unmodified.
