# P10 TASK_REPORT — EAIDK-310 AP6255 WiFi / Bluetooth

Date: 2026-12-28. Board `Fog@100.72.239.86`, COM9 @ 1500000. Stable kernel left bootable.

## 1. Final conclusion

补焊后芯片仍活着，1-bit SDIO 能把整份固件和 NVRAM 写进 RAM 并逐字节读回。HT 时钟从未就绪，蓝牙 UART 在 115200 和 4 Mbaud 都没有应答。软件侧能做的恢复已经做完，接口没有起来。

## 2. Before / after rework

| item | before rework (P9 wifi3) | after 4.7 µF on VIN_LDO |
| --- | --- | --- |
| SDIO enum | 1-bit HS, 50 MHz | same |
| F1 signature | `0x15264345` BCM4345/6 | same |
| HT | `clkctl 0x50` timeout ×2 | same |
| wlan | none | none |
| BT | `0xfc45` timeout, BDADDR zero | same |

Rework did not move the failure stage.

## 3. Experiment matrix

| id | change | result |
| --- | --- | --- |
| P10-A | live recheck on `6.18.55-eaidk310-wifi3` | identical to post-repair log |
| P10-B 400 kHz | DTB `max-frequency=400000`, drop `cap-sd-highspeed` | enum at 400 kHz, F1 OK, HT timeout |
| P10-B 1 MHz | same, 1 MHz | enum, F1 `0x15264345`, HT timeout |
| P10-B 5/10/25 MHz | DTBs built | not finished: matrix service rebooted into a loop; stopped |
| P10-C | real `brcmf_sdio_verifymemory` | firmware 483181 B OK, NVRAM 1504 B OK, then HT timeout |
| P10-E | factory NVRAM | `xtalfreq=37400`, `boardtype=0x6e4`, identical to `nvram_ap6255.txt` |
| P10-F 4 Mbaud | stock `max-speed` | `0xfc45` tx timeout, no UART clock ack |
| P10-F 115200 | DTB `max-speed=115200` | `0xfc45` gone; `0xfc18` tx timeout; reset `-110` |

## 4. SDIO frequency results

| requested | actual (dmesg) | chip id | HT |
| --- | --- | --- | --- |
| 400 kHz | 400000 Hz, no HS | `0x15264345` | timeout `0x50` |
| 1 MHz | 1000000 Hz | `0x15264345` | timeout `0x50` |
| 50 MHz 1-bit | 50000000 Hz (wifi3) | `0x15264345` | timeout `0x50` |
| 5/10/25 MHz | DTB compiled, not booted cleanly | — | — |

Host clock source is 24 MHz class; 400 kHz and 1 MHz divided exactly (`div = 0` in the slot request print means the requested rate was met).

## 5. Firmware / NVRAM readback

Patched module on the running wifi3 tree (`CONFIG_BRCMDBG=y`, so the DEBUG `verifymemory` path is the one that runs):

```
P10 verify OK bytes=483181 base=0x00198000 compared=483181
P10 verify OK bytes=1504 base=0x0025fa20 compared=1504
```

No mismatch line. Download is not the failure.

## 6. HT Avail timeout stage

Order in the patched probe:

1. F1 signature read succeeds (backplane alive on ALP/SDIO clock).
2. Firmware request uses `brcm/brcmfmac43455-sdio` for BCM4345/6.
3. Board-specific `.bin` name misses (`-2`); generic blob loads.
4. Full image and NVRAM verify OK.
5. `brcmf_sdio_htclk` then polls 1 s and prints `clkctl 0x50`.

`0x50` = `SBSDIO_ALP_AVAIL (0x40) | SBSDIO_HT_AVAIL_REQ (0x10)`. HT was requested. `HT_AVAIL (0x80)` never set. Timeout is after download, before the ARM core can run the image (HT is required to release the core).

## 7. Bluetooth low-speed

| speed | first failing opcode | meaning |
| --- | --- | --- |
| 4000000 | `0xfc45` | host asked for 48 MHz UART clock; no reply |
| 115200 | `0xfc18` | host asked for baud update; no reply |

HCI Reset never completes (`BCM: Reset failed (-110)`). This is not a high-speed-only fault. Controller TX is silent at the initial rate.

## 8. Ruled out

- SDIO host pinmux / clock (card enumerates, CMD52/CMD53 backplane works).
- 4-bit-only data corruption as the current blocker (1-bit path reads the chip ID and a 483 kB image correctly).
- Wrong generic firmware image (byte-identical readback).
- Foreign NVRAM (file hash matches factory `nvram_ap6255.txt`).
- UHS 1.8 V switch (already removed in wifi2/wifi3; still HT-dead).
- HT timeout caused by a short SDIO timeout or a skipped verify stub.
- Bluetooth failure only at the >3 Mbaud clock switch.

## 9. Not ruled out

- Module VBAT / VDDIO / VIN_LDO under load after WL_REG_ON (cap added; rail not measured).
- 32.768 kHz at the module LPO pin (RK805 clkout2 is enabled in software; pin not probed).
- 37.4 MHz XTAL amplitude at the module (NVRAM says 37400; HT/PMU never locks).
- UART RX from the module (host sends, no reply at 115200).
- D1–D3 continuity (4-bit still known-bad from P9; not retested this round).

## 10. Most likely root cause

Module clock domain never leaves ALP. Evidence: backplane I/O works, a full RAM image verifies, `HT_AVAIL` stays clear while `HT_AVAIL_REQ` is set, and the BT core (same chip, same XTAL/LPO) does not answer HCI at 115200. That pattern matches a dead or unloaded main crystal / LPO at the module, not a host SDIO or firmware-file bug.

## 11. Code and config actually changed

- Source (WSL build tree only, not the git tree): `brcmfmac/sdio.c` DEBUG `brcmf_sdio_verifymemory` now logs the first mismatch and a summary line.
- Board: `/lib/modules/6.18.55-eaidk310-wifi3/.../brcmfmac.ko` replaced; original saved as `brcmfmac.ko.pre-p10`.
- Board: `/boot/dtb/rockchip/rk3328-eaidk-310-p10a.dtb` installed; extlinux label `rockchip-kernel-6.18.55-eaidk310-wifi-p10a` added. Default restored to `rockchip-kernel-6.18.55-eaidk310-wifi3`.
- `p10-freq-matrix.service` disabled.
- Stable Image `Image-6.18.55-eaidk310-wifi3` was not overwritten.

## 12. Board state at handoff

- Default boot: `6.18.55-eaidk310-wifi3` + original wifi3 DTB.
- SSH/Tailscale reachable after the wifi3 default restore.
- No wlan interface. hci0 comes up and then times out.
- eMMC was not erased. U-Boot was not rewritten.

## 13. Next measurement (human, scope/DMM)

Do these in order, radio powered (after WL_REG_ON, ~15 s into Linux):

| net | pin | tool | pass | fail means |
| --- | --- | --- | --- | --- |
| VIN_LDO | AP6255 pin 23, including the new 0805 | DMM DC, powered | 1.35 V ±10% and not collapsing | LDO input still open or shorted; cap net wrong |
| VBAT | pin 9 | DMM DC | module VBAT spec, typically 3.0–3.6 V | module unpowered |
| VDDIO | pin 22 | DMM DC | 3.3 V or 1.8 V matching SDIO VSEL | I/O rail missing |
| LPO | pin 24 | scope, AC, 10× | 32.768 kHz, swing into the module | software clkout is not reaching the pin |
| XTAL | module crystal pads | scope | ~37.4 MHz sustained after REG_ON | crystal not starting; HT cannot lock |
| UART RX | module BT TX into SoC RX | scope while `hciconfig hci0 up` | edges at 115200 | controller not transmitting; matches `0xfc18` timeout |

Do not add parts until a net is measured open or the crystal is silent. F88P empty pads stay unknown until the schematic net is identified.

## Status fields

- WIFI_STATUS: FAIL (no interface; probe stops after verified download)
- BLUETOOTH_STATUS: FAIL (hci0 exists; no HCI response at 115200 or 4 Mbaud)
- SDIO_1BIT_STATUS: PASS (400 kHz, 1 MHz, 50 MHz; chip id stable; 483181-byte readback OK)
- SDIO_4BIT_STATUS: NOT_RETESTED (P9: backplane read `0xffffffff`; 1-bit path used for all P10 recovery)
- FIRMWARE_READBACK_STATUS: PASS (483181/483181)
- NVRAM_READBACK_STATUS: PASS (1504/1504)
- ALP_CLOCK_STATUS: PASS (`ALP_AVAIL` set in clkctl `0x50`; SDIO backplane works)
- HT_CLOCK_STATUS: FAIL (`HT_AVAIL` never set; `HT_AVAIL_REQ` set)
- HARDWARE_FAULT_EVIDENCE: HT requested and never granted after a verified RAM download; BT silent at 115200. Points at module XTAL/LPO/VIN_LDO, not host SDIO.
- RECOVERY_POSSIBILITY: software recovery exhausted; hardware measurement can still confirm a repairable rail or crystal
- NEXT_ACTION: scope VIN_LDO pin 23, LPO pin 24, XTAL, then UART TX from the module
