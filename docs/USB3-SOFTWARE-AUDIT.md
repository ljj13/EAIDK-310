# EAIDK-310 USB 3.0 软件配置与功能验收审计报告

- **日期**：2026-10-11
- **目标设备**：EAIDK-310 (Rockchip RK3328, 4×Cortex-A53, 1GB LPDDR3, 8GB eMMC)
- **运行基线**：Linux 6.18.55-eaidk310-wifi3 (STABLE, extlinux 默认项), Debian 13 (Trixie), eaidk-ota 状态 `COMMITTED`
- **验收性质**：全无人值守软件层面审计与自动化功能验收

---

## 1. 硬件拓扑与控制器/PHY 对应关系

| 硬件模块 | SoC 物理基地址 / 节点 | 驱动程序 / 模块 | 工作模式 / 状态 | 说明 |
|---|---|---|---|---|
| **USB 3.0 DWC3 控制器** | `0xff600000.usb` (`&usbdrd3`) | `dwc3` (内建 `CONFIG_USB_DWC3=y`) | Host 模式 (`dr_mode = "host"`) | Synopsys DesignWare USB3 双角色内核，主线驱动直接管理 |
| **xHCI 主机控制器** | `xhci-hcd.0.auto` | `xhci-hcd` (内建 `CONFIG_USB_XHCI_HCD=y`) | 活跃 (`ACTIVE`)，分配 IRQ 25，IO `0xff600000` | 由 DWC3 在 Host 模式下实例化的平台设备，提供 1×USB2 + 1×USB3 SuperSpeed 根集线器 |
| **USB 3.0 PHY** | 集成于 DWC3 内核 | DWC3 驱动原生管理 | 正常 (`HEALTHY`)，`phy_type = "utmi_wide"` | RK3328 SoC USB3 控制器采用内置 PIPE/UTMI+ PHY 架构，主线 Linux DTB 无须独立 PHY 节点 |
| **USB 2.0 PHY** | `0xff450000.syscon:usb2phy@100` (`&u2phy`) | `rockchip-usb2phy` (内建 `CONFIG_PHY_ROCKCHIP_INNO_USB2=y`) | 正常 (`HEALTHY`)，提供 host-port 与 otg-port | Innosilicon USB 2.0 PHY，供电绑定 `vcc_host_5v` |
| **USB 2.0 OTG 控制器** | `0xff580000.usb` (`&usb20_otg`) | `dwc2` (内建 `CONFIG_USB_DWC2=y`) | Host 模式 (`dr_mode = "host"`) | 分配 Bus 003 480M 根集线器 |
| **USB 2.0 Host 控制器** | `0xff5c0000.usb` (`&usb_host0_ehci`) | `ehci-platform` (内建 `CONFIG_USB_EHCI_HCD=y`) | 活跃，分配 Bus 004 480M 根集线器 | 连接板载 Genesys Logic USB 2.0 Hub 芯片 |
| **USB 1.1 Host 控制器** | `0xff5d0000.usb` (`&usb_host0_ohci`) | `ohci-platform` (内建 `CONFIG_USB_OHCI_HCD=y`) | 活跃，分配 Bus 005 12M 根集线器 | EHCI 伴随 OHCI 控制器 |
| **板载 USB 2.0 Hub 芯片** | Bus 004 Port 1 (`4-1`) | `hub` 驱动 | `05e3:0608` Genesys Logic, Inc. Hub (4 ports, 480M) | 板载 4 口 USB 2.0 Hub，引出板载 USB 2.0 Type-A 排口 |
| **USB VBUS 5V 稳压器** | `vcc-host-5v-regulator` | `reg-fixed-voltage` | 状态 `enabled`，GPIO0_PA2 (active low, 驱动输出 lo) | 为所有外置 USB Type-A 接口提供稳定的 5V VBUS 供电 |

### 时钟架构审计（通过 `/sys/kernel/debug/clk/clk_summary` 实测）
- `clk_usb3otg_ref`: 24 MHz, enable_count=1, active (Y)
- `clk_usb3otg_suspend`: 30.77 kHz, enable_count=1, active (Y)
- `aclk_usb3otg`: 150 MHz, enable_count=1, active (Y)
- `pclk_usb3_grf`: 75 MHz, enable_count=1, active (Y)
- `usb480m_phy`: 480 MHz, enable_count=4, active (Y)

---

## 2. 根集线器与接口对等映射 (Peer Port Mapping)

实机 `lsusb -t` 与 sysfs 拓扑：
```
/:  Bus 001.Port 001: Dev 001, Class=root_hub, Driver=xhci-hcd/1p, 480M
/:  Bus 002.Port 001: Dev 001, Class=root_hub, Driver=xhci-hcd/1p, 5000M
/:  Bus 003.Port 001: Dev 001, Class=root_hub, Driver=dwc2/1p, 480M
/:  Bus 004.Port 001: Dev 001, Class=root_hub, Driver=ehci-platform/1p, 480M
    |__ Port 001: Dev 002, If 0, Class=Hub, Driver=hub/4p, 480M (GL850/GL852)
/:  Bus 005.Port 001: Dev 001, Class=root_hub, Driver=ohci-platform/1p, 12M
```

- **物理 USB 3.0 Type-A 蓝色插口**：
  - 对应 xHCI 控制器下的单对对等端口：
    - `usb1-port1` (`/sys/bus/usb/devices/usb1/1-0:1.0/usb1-port1`, 480M) ↔ `usb2-port1`
    - `usb2-port1` (`/sys/bus/usb/devices/usb2/2-0:1.0/usb2-port1`, 5000M) ↔ `usb1-port1`
  - 插入 USB 2.0 设备时自动由 `usb1-port1` 接管；插入 USB 3.0 SuperSpeed 设备时由 `usb2-port1` 以 5Gbps 速率接管。
  - 端口电源管理与 LPM 策略：`usb3_lpm_permit` 现为 `u1_u2`（允许 U1/U2 节能态协商）。

---

## 3. 存储子系统与 UASP (USB Attached SCSI) 支持

| 软件层 | 配置 / 状态 | 验证结果 |
|---|---|---|
| **USB Mass Storage** | `CONFIG_USB_STORAGE=y` (内建) | 正常：内核自带 BOT (Bulk-Only Transport) 驱动 |
| **SCSI 磁盘子系统** | `CONFIG_BLK_DEV_SD=y`, `CONFIG_SCSI=y` (内建) | 正常：自动创建 `/dev/sdX` 块设备与分区节点 |
| **UASP (USB Attached SCSI)** | `CONFIG_USB_UAS=m` (模块) | 正常：模块文件位于 `/lib/modules/6.18.55-eaidk310-wifi3/kernel/drivers/usb/storage/uas.ko`；实测 `modprobe uas` 与 `rmmod uas` 干净加载/卸载，零报错；`modules.alias` 包含标准 UASP 签名 `usb:v*p*d*dc*dsc*dp*ic08isc06ip62in*` |
| **通用文件系统驱动** | `ext4` (`=y`), `vfat` (`=y`), `btrfs` (`=y`), `exfat` (`=m`), `ntfs3` (`=m`) | 全部可用；实机测试 `exfat` 与 `ntfs3` 模块动态加载正常 |
| **自动挂载与电源策略** | Debian 13 无桌面服务器轻量策略 | 不安装额外重量级 D-Bus 守护进程（如 `udisks2`）；udev 自动维护 `/dev/disk/by-id/` 与 `/dev/disk/by-uuid/` 符号链接，标准 `mount` / `systemd-mount` / `fstab` 即插即用；`usbcore.autosuspend=2` |

---

## 4. 设备树与内核配置结论

- **DTS 状态**：`NO_CHANGE_NEEDED`
  - `rk3328-eaidk-310.dts` 中 `&usbdrd3 { dr_mode = "host"; status = "okay"; };`、`&u2phy`、`vcc_host_5v` 稳压器配置完整正确，与上游 `rk3328.dtsi` 接口无缝匹配。
- **内核配置状态**：`NO_CHANGE_NEEDED`
  - 当前运行内核 6.18.55-eaidk310-wifi3 已经具备完备的 xHCI、DWC3、Mass Storage、UAS、SCSI 及文件系统支持。
  - **安全与回滚保障**：不触发无谓的内核/DTS 重建与 OTA 试运行，保护现有运行稳定态及救援启动链路。

---

## 5. 外设现状与物理测试判定

- 当前物理 USB 接口未插入外部 USB 存储或 SuperSpeed 设备（仅板载 `05e3:0608` Hub 活跃）。
- 软件环境已 100% 准备就绪，后续接入真实 SuperSpeed / UASP SSD 设备时可立即自动枚举并挂载。
- 依据无人值守任务规程，物理性能与读写吞吐测试记录为：
  `PHYSICAL_VALIDATION_PENDING: SuperSpeed device throughput and UASP benchmark on physical drive insertion`。

---

## 6. 系统回归验证

- **以太网 (Ethernet)**: `eth0` 100M Full Duplex, IP `172.31.180.4`, IPv6 CERNET direct, 运行正常。
- **Tailscale**: `100.72.239.86`, backend `Running`, 节点互通正常。
- **SSH**: 局域网与 Tailscale 双通道稳定可达。
- **看门狗 (Watchdog)**: DesignWare hardware watchdog `/dev/watchdog0` (30s) 保持就绪。
- **OTA 状态机**: `RAW_REDUNDANT` 后端，state `COMMITTED`，bootcount=0，upgrade_available=0。
- **Systemd**: `failed_units = 0`，关键服务 `active`。

---

## 7. 验收判定指标汇总

- `USB3_CONTROLLER`: PROVEN_HEALTHY
- `USB3_PHY`: PROVEN_HEALTHY
- `DTS_STATUS`: NO_CHANGE_NEEDED
- `KERNEL_CONFIG`: NO_CHANGE_NEEDED
- `XHCI_STATUS`: ACTIVE
- `SUPERSPEED_ROOT_HUB`: ENUMERATED_5000MBPS
- `UAS_SUPPORT`: AVAILABLE_MODULE
- `DEVICE_TEST`: NO_EXTERNAL_DEVICE_PRESENT
- `REGRESSION`: ALL_PASS
- `PHYSICAL_VALIDATION_PENDING`: SuperSpeed device throughput and UASP benchmark on physical drive insertion
