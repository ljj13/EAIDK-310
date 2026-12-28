# Rescue strategy

## Logical rescue kernel (current)

6.12.108-eaidk310-zramfix1 is the designated **rescue** kernel: it stays
installed as a protected extlinux entry on eMMC. Select it by label over
serial, not by menu order. A failed RAW_REDUNDANT trial normally targets
the unpromoted stable DEFAULT, not the rescue entry.

A prepared rescue TF card is an independent boot path: U-Boot's
`boot_targets=mmc1 mmc0 …` scans the SD before eMMC, so a card with a
bootable prefix boots without touching eMMC.  Since P10 the card is
produced by an automated, hash-pinned flow:
`rescue/build-rescue-tf.sh` (image) + `rescue/verify-rescue-tf.sh`
(loopback acceptance), with the on-card `eaidk-rescue` repair toolkit.
See [rescue/README-P10.md](../rescue/README-P10.md) for provenance,
layout and the double-run verification record.  The final write-to-card
and boot test remain physical steps
(RESCUE_TF_STATUS=READY_FOR_PHYSICAL_VALIDATION).

## Bootloader-level failure (on-site only)

If eMMC cannot boot at all: rescue SD (above), serial console
(ttyS2 1500000 8N1) or Maskrom USB recovery. See [eMMC recovery](emmc-recovery.md).

## Historical baseline

The 6.8.4 factory image write-card flow is retired from the current
rescue model.  The binary remains archived on the
[v2026.09.05 GitHub Release](https://github.com/ljj13/EAIDK-310/releases/tag/v2026.09.05)
for provenance; extracted vendor layout facts live in
[vendor/README.md](../vendor/README.md).
