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
