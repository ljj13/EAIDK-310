# eMMC recovery and rollback models (current)

## Layer 1 — OTA failure (automatic)

During an armed RAW_REDUNDANT trial, before promotion, the normal path is:

```text
candidate failure (panic / hang / userspace failure)
  → hardware watchdog reset (or panic reset)
  → raw bootcount exceeds bootlimit=1
  → altbootcmd → stable DEFAULT in /extlinux/extlinux.conf
  → network + Tailscale recover
```

Automatic fallback is not a committed state. Verify the running kernel,
extlinux DEFAULT, both sectors and the OTA state before any mutation:

```sh
uname -r
eaidk-ota --backend raw status
eaidk-ota --backend raw audit
eaidk-bootstate inspect --backend raw --raw-device /dev/mmcblk2 --strict --json
```

On a rescue TF built from the current toolkit, `eaidk-rescue bootstate`
provides strict read-only JSON inspection. It accepts no additional arguments.

Use the authorized [OTA rollback procedure](../tests/reference/legacy-ota/README.md) for a failed
trial on an identified board with the original stable DEFAULT and matching
four-way authorization, then recheck both records. If DEFAULT has already
changed, rollback is not a menu repair: investigate the promotion first.
Only a commit retry after promotion can accept the original or promoted
stable label for that same candidate, bundle and backend. Do not issue direct
sector writes, create a marker or switch to a file backend. If a clear was
interrupted, an old armed copy may remain. Losing the newer committed copy
can make `0/1` eligible for a trial again; `1/1` exceeds the limit on the
next increment. On disagreement with the expected lifecycle, I/O failure,
missing redundancy or identity mismatch, stop and preserve the evidence
for on-site recovery. Do not blindly reboot or retry a mutation.

## Layer 2 — stable entry broken (manual)

If the stable entry fails but the menu remains readable, interrupt U-Boot
over serial and select the previous verified entry or the independent
6.12.108 rescue entry by label, not by menu order. Check the [current
roles](../README.md) against the actual board. If `/boot` itself is
unreadable, use the independent recovery path below.

## Layer 3 — bootloader failure (on-site)

U-Boot/idbloader damage is NOT recoverable remotely:

1. rescue SD: `boot_targets=mmc1 mmc0 …` scans the SD first; a prepared
   rescue card boots without touching eMMC
2. serial console (ttyS2, 1500000 8N1) for U-Boot shell recovery
3. Maskrom USB recovery (rkdeveloptool) as the last resort

Backup before touching the bootloader chain, readback-verify after, and
never flash without on-site access. The [RAW region map](../bootloader/u-boot-eaidk310/docs/EMMC-RAW-REGION.md)
is distinct from the [LOADER window](build-uboot.md#deployment-format).
The old P3.6 file-backend flash plan is **RETIRED**, not a repair procedure.

## Historical baseline

The 6.8.4 factory image (Git LFS-free copy retained on the v2026.09.05
GitHub Release) is a **historical recovery baseline**, not a current
recovery path.  The vendor layout facts extracted from it are documented
in [vendor/README.md](../vendor/README.md).
