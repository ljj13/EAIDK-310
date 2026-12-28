# EAIDK-310 U-Boot — failsafe-raw

唯一生产目标为 `failsafe-raw`，OTA 状态后端为 **RAW_REDUNDANT**。在 Linux 主机按[构建说明](../../docs/build-uboot.md)运行 `scripts/build-cross-failsafe-raw.sh`，同时生成 `control` 对照。构建不会部署到设备。

补丁按顺序应用：0001 板级描述及对照配置；0002 为 RAW 配置保留稳定菜单 `altbootcmd`；0003 注册 RAW 驱动及生产配置；0004 接管试验 watchdog。保留公共计数框架 `CONFIG_BOOTCOUNT_LIMIT`、`bootlimit=1` 和 ext4 读取。文件计数后端 `BOOTCOUNT_EXT` 已 **RETIRED**，旧实验只在历史版本复现，见[决策记录](docs/BACKEND-COMPARISON.md)。

`bootcount_eaidk310_raw` 在 eMMC 上使用两份 512 字节记录（LBA `0x6400`、`0x7800`）。`0x6C00` 仅用于诊断。设备身份不符时拒绝试验；单份记录 CRC 失效时，另一份仍可生效，包括旧的 armed 状态。详见[扇区布局及判定规则](docs/EMMC-RAW-REGION.md)和[恢复说明](../../docs/emmc-recovery.md)。

## 安全边界

- 构建脚本只读取干净的上游源码，并把补丁应用到 `mktemp` 生成的临时副本。
- 脚本只生成普通文件，不包含任何块设备或物理磁盘写入功能。
- eMMC 必须保持 unmounted，且本实验永远不向 eMMC 写入。
- 后续打包只允许替换 TF 前缀中的 8–12MiB U-Boot proper 区；物理测试必须另行经过 dry-run、磁盘身份和读回校验。

## 锁定源码

```bash
git clone https://github.com/u-boot/u-boot.git ~/src/u-boot-v2024.07-rc1
git -C ~/src/u-boot-v2024.07-rc1 checkout --detach \
  38ea74d6d5c05224acdb03f799897c1bdd56f8cc
```

源码必须处于上述提交且无任何已跟踪或未跟踪改动；验证脚本还会检查补丁可应用性。

## Debian 原生构建依赖

```bash
sudo apt-get install --no-install-recommends \
  build-essential bc bison flex libssl-dev libgnutls28-dev \
  device-tree-compiler swig python3-dev python3-setuptools python3-pyelftools
```

板上已经配置 384 MiB zram。为避免 1GiB 内存系统在链接阶段发生内存压力，原生构建固定使用 `-j1`。

## 历史 Wi-Fi 交接实验构建（非生产）

以下命令从 `bootloader/` 运行。`control` 关闭 Wi-Fi SDIO；`sdio-handoff` 额外启用 GPIO1_C2 pwrseq 与 125MHz SDIO。两者只用于对照无线模组的上电交接。

在 EAIDK310 Debian/ARM64 上：

```bash
bash u-boot-eaidk310/scripts/build-native.sh \
  ~/src/u-boot-v2024.07-rc1 \
  ~/build/eaidk310-uboot-$(date -u +%Y%m%dT%H%M%SZ)
```

在安装了 GNU AArch64 交叉工具链的 Linux 主机上：

```bash
bash u-boot-eaidk310/scripts/build-cross.sh \
  ~/src/u-boot-v2024.07-rc1 \
  ~/build/eaidk310-uboot-cross-$(date -u +%Y%m%dT%H%M%SZ)
```

每个变体输出 `u-boot-dtb.bin`、选中的 `dts/dt.dtb` 和反编译的 `live.dts`。脚本会验证 payload 不超过 1,046,528 字节、板型字符串为 `Rockchip RK3328 EAIDK310`，并核对 control/handoff 的 SDIO 状态、频率和复位引脚。
