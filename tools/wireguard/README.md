# P11 — EAIDK-310 WireGuard dual-stack gateway

本目录是独立、可复用的部署工具，不包含生产配置或真实密钥。默认只授权一个开发板对等端；不是通用 VPN 或公共代理。

## 拓扑与已选资源

```text
EAIDK-310                                               Tencent Cloud
kernel WireGuard 10.66.0.2/24                           kernel WireGuard 10.66.0.1/24
Endpoint 127.0.0.1:51819  ── wstunnel client ── IPv6 TCP/443 WSS ── wstunnel server
                                                      └─ UDP 127.0.0.1:51820
公网 IPv4 新连接 ── mark 0x66 / table 66 ── wg-eaidk ── /32 单 peer ── masquerade eth0
原生 IPv6、校园网 IPv4、Tailscale、回环和已有非零 mark：保持原路径

第三方管理员 ── TCP/2222 (v4 或 v6) ── systemd-socket-proxyd ── 10.66.0.2:22
```

接口 `wg-eaidk`，隧道 `10.66.0.0/24`，服务端 `.1`、板端 `.2`，UDP `51820`，保活 `25s`，MTU 两端 `1280`。板端策略表 `66`、连接标记 `0x66`；服务器只把 WireGuard 的 `10.66.0.2/32` peer 的 IPv4 转发到 `eth0`。

**传输实现说明：** 现场原生 IPv6 可用，但校园出口的裸 UDP 不能建立可用握手；若云侧 51820 无入站放行，应保留 WireGuard 内核实现，通过固定的官方 `wstunnel v10.5.2` 把 UDP 承载在原生 IPv6 TCP/443 的 WSS 中。板端仍运行内核 WireGuard；WireGuard 自身 Endpoint 是本地 `127.0.0.1:51819`，公网 Endpoint 配置为腾讯云的 IPv6 字面地址加 `:443`。没有 DNS、Tailscale、ShellCrash 或 Windows FlClash 依赖。wstunnel 首次安装生成自签 TLS 证书；当前客户端不校验证书链，内层身份与机密性由各自生成的 WireGuard 密钥保障。生产级证书固定是后续加固项，不是本轮已实现能力。

## 文件

| 文件 | 用途 |
| --- | --- |
| `install-server.sh` | 腾讯云端幂等安装：固定版本/哈希 wstunnel、独立密钥、仅 `/32` peer、转发/NAT、双栈 SSH socket |
| `install-board.sh` | 开发板幂等安装：内核 WireGuard、WSS 客户端、按连接标记选路、健康守护 timer |
| `server/wg-eaidk-firewall.sh` | 仅管理自有 `inet wg_eaidk` 表；`apply` / `remove` |
| `board/wg-eaidk-policy.sh` | `apply` / `remove` / `guard`；守护只在隧道健康时启用出口，不可用时撤回自有策略 |
| `board/nft-wg-policy.nft` | 板端只读 IPv4/RFC1918 例外的连接标记规则 |
| `eaidk-wg` | 安装后的 `status`、`recover`、`uninstall --yes`；状态不打印私钥 |
| `examples/` | 仅含占位值：两端环境变量、WireGuard 配置模板 |

`eaidk-health wireguard` 同时复用现有健康工具输出机器可读 JSON。运行时需 root 读取 `wg` 与 nft；无权时明确返回 `available=false, permission_required=true`，不伪造健康。

## 安装

前提：systemd、root；`install-*.sh` 会通过 apt 补装缺少的 `wireguard-tools`、`nftables`、`curl` 或 `iproute2`。服务器首次生成 TLS 时需要 `openssl`。首次下载 wstunnel 需要访问官方 GitHub release；脚本固定校验 SHA-256。两端均采用 `bash`、`wg`、`iproute2`、`nft`、systemd。

1. 将本目录放到各自主机的受信任临时位置，例如 `/root/eaidk-wireguard/`；不要复制真实生产 env 到仓库。
2. 两端**各自**预生成独立密钥（不离开本机、不回显、不入 Git）：

   ```bash
   sudo install -d -m 700 /etc/wireguard /etc/eaidk-wg
   sudo bash -c 'umask 077; [ -s /etc/wireguard/wg-eaidk.key ] || wg genkey > /etc/wireguard/wg-eaidk.key; chmod 600 /etc/wireguard/wg-eaidk.key'
   sudo sh -c 'wg pubkey < /etc/wireguard/wg-eaidk.key'   # 只交换这一行公钥
   ```

3. 从对应 example 各复制一份 `server.env` / `board.env` 到 `/etc/eaidk-wg/`，权限 `600 root:root`。替换客户端/服务端公钥、IPv6 字面 endpoint（`[v6]:443`）、网卡等。保留示例端口规划；有冲突先改 env，并核对表中已匹配的 nft 规则。示例文件本身不是生产配置。
4. 分别执行 `sudo bash install-server.sh` 与 `sudo bash install-board.sh`。首次没有 env 时脚本会创建权限受控的示例并停止，填写后再运行。已有同主机密钥会被采纳，不轮换；相同配置重跑不产生新密钥/配置。需要回滚的历史文件在 `/var/backups/eaidk-wg/`（root-only）。
5. 云安全组/上游 ACL 需要允许板端到服务器原生 IPv6 TCP/443 出/入站（wstunnel）。公网 SSH 还需入站 TCP/2222（IPv4 与 IPv6）；工具不修改云安全组。SSH/22 不重定向、不修改。无需对公网放行 UDP51820、板端 7890 等内部服务。

脚本不会重装系统、重启整机、改内核/DTB/U-Boot/extlinux，不会删除 Tailscale/ShellCrash，也不会 flush 整个 ruleset；新增独立 nft 表/规则。生产安装前仍应先审计冲突并按需设置人工回滚窗口。

## 运维与验收

```bash
sudo eaidk-wg status                       # 后端地址/MTU/握手/计数/策略/服务/失败单元
sudo eaidk-health wireguard --json         # 健康工具 WireGuard 视图（只返回公钥视图）
sudo systemctl list-timers wg-eaidk-policy.timer
sudo eaidk-wg recover                      # 手工触发自愈检查；板端与 guard 同一逻辑
```

期望：板端普通 `curl -4 https://ifconfig.co` 为云端 IPv4；`curl -6 https://ifconfig.co` 仍为校园原生 IPv6；`ip route get 192.168.84.3` 走原 `eth0` gateway；Tailscale 走 `tailscale0`/table 52；主默认路由始终仍是原 DHCP 默认。`curl --interface eth0` 是显式绕过策略的原始校园路径，不作为隧道出口验收。服务器端 `wg show` 只显示板端公钥、endpoint 与计数；`allowed ips` 必须是 `10.66.0.2/32`。

自愈设计：wstunnel 单元 `Restart=always`、起始重试 3 秒、指数退避至 60 秒且不设永久失败上限（systemd 支持时 `RestartSteps=5`）。板端 `wg-eaidk-policy.timer` 每约 30 秒在服务均活跃且首 peer 握手不旧于 `WG_MAX_HANDSHAKE_AGE`（默认 180s）时确保标记策略存在；否则删除本工具的 nft、fwmark 规则、表 66 路由，恢复内核主路由原始 IPv4 行为。守护还会尝试拉起已禁用以外的已启用但停止单元；若两个单元仍活跃而握手超过 180s，会重启板端 wstunnel 清除其内部退避，同类强制重启冷却 `WG_TRANSPORT_RESTART_COOLDOWN`（默认 90s），避免形成快速重启环。因此只停传输或断开到下次守护之间可能短暂出现 `transition-or-degraded`；失败开放不是零延迟。离线时原生 IPv6 与备用管理仍保留。

外网入口：服务器原始 SSH/22 不动。`wg-eaidk-ssh-proxy.socket` 在 `[::]:2222` 以 `BindIPv6Only=both` 同时接 v4/v6，按连接启动 `systemd-socket-proxyd` 纯 TCP 转发到板端 22，不终止 SSH，故客户端看到的仍是开发板原有 host key。板端 OpenSSH 应采用无 root 密码、无口令/键盘交互、仅公钥、禁空密码。有效策略应在安装时用 `sudo sshd -T` 审计；工具**不自动改写 sshd 配置**，不满足时先修复再公开端口。云防火墙放行前，云本地转发能工作不代表公网已可达。

卸载/回滚（会中断服务并删除本工具凭据；未在现网执行破坏性测试）：

```bash
sudo eaidk-wg uninstall --yes
```

只移除自有单元、库、配置/密钥、策略表与路由；不删无关软件。服务器仅当记录的先前 `ip_forward` 为 0 才恢复 0，只移除校验命中固定哈希的 wstunnel。root-only 备份保留供人工回滚。确需从备份恢复时先停相关单元，再逐文件审核、恢复权限并用 `systemctl daemon-reload`；不要直接覆盖无关生产配置。

## 已知边界

- 已实际跑过的验收及原始数值、未测试项集中在工作区根目录的 `TASK_REPORT.md`（含实际地址，不属于可提交的仓库模板）。本轮没有重启任一整机，所以 `REBOOT_VALIDATION=NOT_TESTED`；开机自启依据 enabled 单元与真实服务级恢复测试，不等同整机重启验收。
- IPv6 地址变化后的重新连接依赖原生路由与 wstunnel/systemd 重试；本轮服务级恢复通过，但未模拟运营商分配新前缀。Endpoint 为字面地址，服务端若更换 IPv6 必须更新 env 并重跑安装；不依赖 DNS。
- 吞吐为短时限速前单流采样，仅说明可用量级，不是线路容量。
- 自签 WSS 证书未做客户端证书固定；如需隐藏流量特征或更强传输认证，另行设计，不在本轮承诺范围。
