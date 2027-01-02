# EAIDK-310 hardware archive

This directory indexes hardware-facing material that is safe to publish. It is
not a substitute for the board schematic or RK3328 datasheet.

## In this repository

- [`st7789/`](st7789/) — the P10 ST7789 SPI experiment notes, a historical
  decompiled DTS, its compiled DTB, and the userspace test service. These are
  historical artifacts, not the production Wi-Fi 3 device tree.
- [`experiments/rk3328-dts/`](experiments/rk3328-dts/) — source-only snapshot of
  three ST7789/SPI test DTS variants and two early CYW43455 Wi-Fi bring-up DTS
  variants recovered from local experiment directories. The README there
  records provenance, SHA256 and the limits of each variant.
- [`../docs/hardware-status.md`](../docs/hardware-status.md) — maintained
  hardware support matrix and known limits.
- [`../docs/P10-FINAL-REPORT.md`](../docs/P10-FINAL-REPORT.md) — P10 board
  measurements and recovery findings.

The production boot configuration remains with the kernel release assets and
`source-lock` model; do not install an experimental DTS/DTB from this directory
over a production boot entry.

## Local-only material

Schematic sheets, vendor datasheets, board photographs, raw boot-backup
fragments and telemetry snapshots are kept outside Git unless redistribution is
clearly permitted and the content is sanitized. At the P17.0 audit the known
local Windows archive was:

```text
hardware/
  measurements/
    p10-zram/                 P10 zram measurement JSON/text and helper source
    kernel-baseline/6.8.4/    historical live kernel config, DTS/DTB, extlinux
    p12-baseline/             historical P12 live DTS/config snapshots
```

These measurements can contain machine-specific identifiers and production
settings; they are intentionally local-only evidence. No `GAI-2000` schematic,
RK3328 TRM/datasheet PDF or EAIDK-310 schematic PDF was found in
`D:\Project\EAIDK310`, `D:\Project`, or the current user's Desktop/Documents/
Downloads during the P17.0 audit. That is a missing-reference finding, not a
claim that later pinmux work has been confirmed against a schematic.

## Reproduction and provenance

The committed DTS files are historical text inputs copied from the original
local test directories, with hashes in the experiment README. Raw DTBs,
compiled ELF files, deployment extlinux snapshots and unrelated STM32 test
firmware stay local. Build instructions are in
[`../docs/build-linux.md`](../docs/build-linux.md); workspace retention and
toolchain recovery are documented in
[`../docs/workspace.md`](../docs/workspace.md).
