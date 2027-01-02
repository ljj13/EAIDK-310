# Legacy Python OTA test reference — EAIDK-310

> **Retired — test oracle only.** P16.4 replaced the Python operator with the
> C23/C++23 native utilities. This directory is retained to provide an
> independently executable oracle for differential tests and frozen test
> fixtures. It is not packaged, installed, enabled, or called by production,
> and must not be used to authorize or mutate a live bootstate. The contract
> below is historical reference material; the production implementation and
> recovery procedure live in [`native/`](../../../native/) and
> [`docs/native.md`](../../../docs/native.md).

Historical production contract:

```
FAILSAFE_BOOT_BACKEND=RAW_REDUNDANT
KERNEL_OTA_FRAMEWORK=PRODUCTION_READY
REMOTE_OTA_ELIGIBLE=YES
BOOT_MUTATIONS_REQUIRE_LOCAL_AUTHORIZATION=YES
```

Rollback backend is the `failsafe-raw` U-Boot variant: a raw dual-copy
bootstate record pair inside the audited eMMC 12–16 MiB tail — no
filesystem, journal or U-Boot environment dependency.

## Bootstate layout

| Sector | Content |
| --- | --- |
| LBA `0x6400` (25600, 12 MiB + 512 KiB) | record A |
| LBA `0x7800` (30720, 15 MiB) | record B |
| LBA `0x6C00` (27648, 13.5 MiB) | diagnostic breadcrumb (observability only) |

Record (512 bytes): magic `EA310BS1`, format version, bootcount,
`upgrade_available`, candidate slot/label, monotonic sequence (u32 LE),
CRC32 over bytes 0–507.  Selection: usable = magic ∧ version ∧ CRC;
the newer sequence wins by [signed 32-bit delta](../bootloader/u-boot-eaidk310/docs/EMMC-RAW-REGION.md);
equal-sequence conflicts reject both copies.
U-Boot falls back to stable on a device identity mismatch, sector read error,
no usable copy or conflict. The hardware gate checks eMMC manfid `0xd6`,
product `HBD08G` and minimum capacity `0x1d2000000` bytes. DIAG is never a vote.

**One valid copy is enough for U-Boot.** A readable sector with a bad CRC
is different from an I/O error. If a newer committed record is lost, a
surviving `bootcount/upgrade_available` of `0/1` can start another trial
after a successful store. A surviving `1/1` increments past `bootlimit=1`
and routes to stable. CRC validates bytes, not freshness.

The RAW-only Linux helper requires two valid copies for mutations. Arm
rejects an already armed state and reserves five sequence increments for
arm, trial, rollback and two clear writes. It writes the non-selected copy.
Clear commits to the other sector first. If the selected
record was armed it then commits the original sector too, so a completed
clear in that case leaves two committed records. This is **not** an atomic
two-sector transaction: interruption can leave an older armed copy. A legacy
pair is not migrated by inspection. After errors inspect both sectors and
stop before another trial; see [recovery](../docs/emmc-recovery.md).

## Watchdog trial chain

```text
U-Boot armed trial
  → bootcount driver starts dw_wdt (30 s TOP)
  → kernel probe marks WDOG_HW_RUNNING and auto-pings
    (CONFIG_WATCHDOG_HANDLE_BOOT_ENABLED=y)
  → eaidk-trial-feed service opens /dev/watchdog0 and feeds every 10 s
    while upgrade_available=1
  → health PASS → commit → feeder stops the watchdog (magic 'V') and exits
```

A candidate that panics, hangs or never reaches the feeder stops the
feed; the watchdog resets the SoC; the next boot exceeds `bootlimit=1`
and `altbootcmd` boots the still-stable extlinux DEFAULT. A plain `close()` does
NOT stop a U-Boot-started watchdog (it fires ~28 s later) — magic `'V'`
is the only clean stop; the feeder implements this.

## Commands

`eaidk-ota` (run as root):

| command | purpose |
| --- | --- |
| `inspect <bundle>` | summarize a bundle |
| `verify <bundle> --release <rel>` | 22-check manifest-exhaustive verification |
| `stage <bundle>` | atomic staging, SHA-pinned marker |
| `install-candidate` | install Image/uInitrd/DTB **and** /lib/modules/<release> (atomic, hash-verified) |
| `status` | state machine + backend + bootstate |
| `health` | critical boot layer + remote/network layer |
| `arm` | arm the raw backend for one candidate trial |
| `commit` | clear trial + record promotion |
| `rollback` | clear trial + record rollback |
| `inventory` / `audit` | inspect running release, menu references, roles and module trees |
| `prune-staging --keep 0` | preview collection of unprotected staging data; protected objects do not consume the keep count |
| `prune-kernels <full-release>` | preview retirement of one obsolete managed installation |

Pruning defaults to dry-run. Inspect the reasons before adding `--yes`.
Use `eaidk-ota --backend raw` on the RAW board. Never infer the previous
kernel from a version prefix or staging history. After promotion perform a
separate normal boot, verify committed RAW state and health, then obtain
fresh local authorization for kernel retirement. Recheck `audit` afterward.
Keep the independent rescue assets
and any DTB shared by an experimental entry. Staging GC is not uninstall.

`eaidk-bootstate` requires explicit `--backend raw` after the subcommand.
For read-only diagnosis on the identified board:

```sh
eaidk-bootstate inspect --backend raw --raw-device /dev/mmcblk2 --strict --json
```

| command | purpose |
| --- | --- |
| `inspect` | decode records A/B (+ breadcrumb), report selection and fail-closed state |
| `arm` / `clear` | low-level, locked sector updates; use the authorized OTA workflow for production, not direct writes |
| `simulate` | model consecutive U-Boot boots against the current state |

`RawBootstateBackend` is the only supported backend. A missing or unknown
`/boot/eaidk-ota/BACKEND` marker is not permission to write. The installed
marker must name `RawBootstateBackend 1`; `NoBackend` denotes refusal, not
a storage implementation. An explicit backend selection is not authorization.
The ext4 bootcount file backend is **RETIRED**. Old markers, file paths and
CLI options do not select RAW. Do not create a marker to work around refusal.

## Safety

Only the physical console can issue a local authorization token. For
`install-candidate`, `arm`/`try`, `commit` and `rollback`, the token must
match **all four** values: stable extlinux DEFAULT label (`--stable`), full
candidate release (`--candidate`), staged digest (`--bundle-sha256`) and
backend (`RAW_REDUNDANT`, bound by `authorize-local`). Missing, unbound or
expired tokens are insufficient. Reauthorize on the new boot as needed.

If menu promotion succeeded but clear failed, **only a commit retry** may
accept either the original stable label or the already promoted label, and
only when DEFAULT is now that exact candidate. The other three bindings
must still match. `rollback` refuses a changed DEFAULT; it cannot undo menu
promotion by clearing a counter. `prune-kernels --yes` retains its separate
local authorization and post-reboot retirement checks; it does not require
the candidate tuple.

Install refuses to overwrite existing boot files or
module trees with different content.  Kernel OTA never touches U-Boot,
idbloader, BL31/ATF, the GPT or the raw bootstate layout ABI.

Current recovery guidance: [eMMC recovery](../docs/emmc-recovery.md).
Historical investigations and rehearsal evidence (not activation instructions):
[P3.5/P3.6](docs/history/README-p35-p36-era.md),
[docs/PHASE9-WATCHDOG.md](docs/PHASE9-WATCHDOG.md),
[docs/REHEARSAL-PLANS.md](docs/REHEARSAL-PLANS.md).
