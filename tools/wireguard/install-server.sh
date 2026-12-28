#!/bin/bash
# P11 Tencent Cloud installer: WireGuard IPv6-over-WSS listener (kernel local UDP),
# single-peer NAT egress, and dual-stack public TCP/2222 -> board sshd.
# Idempotent. Does not restart the host, alter other proxy listeners, flush rules,
# change SSH/22 or install a general-purpose public proxy.
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "$0")" && pwd)"
ENV_FILE="${EAIDK_WG_CONFIG:-/etc/eaidk-wg/server.env}"
BACKUP=/var/backups/eaidk-wg

say() { printf '[p11-server] %s\n' "$*"; }
die() { printf '[p11-server] ERROR: %s\n' "$*" >&2; exit 1; }
[[ $EUID -eq 0 ]] || die "run as root"

if [[ ! -f "$ENV_FILE" ]]; then
  install -d -m 700 /etc/eaidk-wg
  install -m 600 "$SCRIPT_DIR/examples/server.env.example" "$ENV_FILE"
  die "created $ENV_FILE from the example; fill it in and rerun"
fi
# shellcheck disable=SC1090
source "$ENV_FILE"

need_pkgs=()
for cmd in wg wg-quick ip nft systemctl curl sha256sum awk sed grep mktemp; do
  command -v "$cmd" >/dev/null 2>&1 && continue
  case "$cmd" in
    wg|wg-quick) need_pkgs+=(wireguard-tools) ;;
    ip) need_pkgs+=(iproute2) ;;
    nft) need_pkgs+=(nftables) ;;
    curl) need_pkgs+=(curl) ;;
    *) die "required command missing: $cmd" ;;
  esac
done
if ((${#need_pkgs[@]})); then
  command -v apt-get >/dev/null || die "install missing commands first: ${need_pkgs[*]}"
  mapfile -t need_pkgs < <(printf '%s\n' "${need_pkgs[@]}" | sort -u)
  DEBIAN_FRONTEND=noninteractive apt-get update -qq
  DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "${need_pkgs[@]}"
fi

WG_IFACE="${WG_IFACE:-wg-eaidk}"
WG_ADDRESS="${WG_ADDRESS:-}"
WG_LISTEN_PORT="${WG_LISTEN_PORT:-51820}"
WG_MTU="${WG_MTU:-1280}"
WG_BOARD_ADDRESS="${WG_BOARD_ADDRESS:-10.66.0.2/32}"
WG_WAN="${WG_WAN:-eth0}"
WG_BOARD_PUBLIC_KEY="${WG_BOARD_PUBLIC_KEY:-}"
WG_PUBLIC_ENDPOINT="${WG_PUBLIC_ENDPOINT:-}"
WG_TLS_SERVER_NAME="${WG_TLS_SERVER_NAME:-eaidk-wg.internal}"
WG_TLS_CERT="${WG_TLS_CERT:-/etc/wstunnel/server.crt}"
WG_TLS_KEY="${WG_TLS_KEY:-/etc/wstunnel/server.key}"
WG_PUBLIC_SSH_ENABLED="${WG_PUBLIC_SSH_ENABLED:-1}"
WG_PUBLIC_SSH_PORT="${WG_PUBLIC_SSH_PORT:-2222}"
WG_SSH_TARGET="${WG_SSH_TARGET:-10.66.0.2:22}"
WG_SSH_CONNECTIONS_MAX="${WG_SSH_CONNECTIONS_MAX:-32}"

[[ "$WG_IFACE" =~ ^[a-zA-Z0-9_.-]{1,15}$ ]] || die "invalid WG_IFACE"
[[ "$WG_ADDRESS" =~ ^10\.66\.0\.1/[0-9]+$ ]] || die "WG_ADDRESS must be cloud tunnel address"
[[ "$WG_BOARD_ADDRESS" =~ ^10\.66\.0\.2/32$ ]] || die "WG_BOARD_ADDRESS must be the single board /32"
[[ "$WG_WAN" =~ ^[a-zA-Z0-9_.-]+$ ]] || die "invalid WG_WAN"
[[ "$WG_BOARD_PUBLIC_KEY" =~ ^[A-Za-z0-9+/]{43}=$ && "$WG_BOARD_PUBLIC_KEY" != REPLACE* ]] || die "set WG_BOARD_PUBLIC_KEY to the board public key"
[[ "$WG_PUBLIC_ENDPOINT" =~ ^\[[0-9a-fA-F:]+\]:[0-9]+$ ]] || die "WG_PUBLIC_ENDPOINT must be a bracketed native IPv6 literal"
[[ "$WG_LISTEN_PORT" =~ ^[0-9]+$ && "$WG_PUBLIC_SSH_PORT" =~ ^[0-9]+$ && "$WG_SSH_CONNECTIONS_MAX" =~ ^[0-9]+$ ]] || die "invalid port/limit"
[[ "$WG_MTU" =~ ^[0-9]+$ ]] || die "invalid WG_MTU"
[[ "$WG_TLS_SERVER_NAME" =~ ^[a-zA-Z0-9.-]+$ ]] || die "invalid TLS server name"
[[ "$WG_SSH_TARGET" =~ ^[0-9.]+:[0-9]+$ ]] || die "invalid WG_SSH_TARGET"
[[ "$WG_TLS_CERT" =~ ^/[a-zA-Z0-9_./-]+$ && "$WG_TLS_KEY" =~ ^/[a-zA-Z0-9_./-]+$ ]] || die "invalid TLS path"
[[ "$WG_PUBLIC_SSH_ENABLED" =~ ^[01]$ ]] || die "WG_PUBLIC_SSH_ENABLED must be 0 or 1"
if ss -lnt "sport = :$WG_PUBLIC_SSH_PORT" 2>/dev/null | grep -q LISTEN && [[ ! -f /etc/systemd/system/wg-eaidk-ssh-proxy.socket ]]; then
  die "TCP/$WG_PUBLIC_SSH_PORT already belongs to another listener"
fi
export WG_IFACE WG_ADDRESS WG_LISTEN_PORT WG_MTU WG_BOARD_ADDRESS WG_WAN WG_BOARD_PUBLIC_KEY WG_TLS_SERVER_NAME WG_TLS_CERT WG_TLS_KEY

install -d -m 700 /etc/eaidk-wg /etc/wireguard "$BACKUP"
printf 'server\n' > /etc/eaidk-wg/role
chmod 644 /etc/eaidk-wg/role
install -m 755 "$SCRIPT_DIR/server/wg-eaidk-firewall.sh" /usr/local/sbin/wg-eaidk-firewall.sh
if [[ -f "$SCRIPT_DIR/eaidk-wg" ]]; then install -m 755 "$SCRIPT_DIR/eaidk-wg" /usr/local/sbin/eaidk-wg; fi

# Pinned official wstunnel v10.5.2. A matching existing binary is not replaced.
arch="$(uname -m)"
case "$arch" in
  aarch64) wg_pin=6f319279a5da12cf3158872e5ef408d1bfe3236e3a3cb3cd8467c95fbd8179d0; wg_asset=wstunnel_10.5.2_linux_arm64 ;;
  x86_64) wg_pin=c2f6198fde46a064e7b1a703fbe4be3cc774bd29bbc738782eb5855492d18717; wg_asset=wstunnel_10.5.2_linux_amd64 ;;
  *) die "unsupported architecture for pinned wstunnel: $arch" ;;
esac
actual="$(sha256sum /usr/local/bin/wstunnel 2>/dev/null | awk '{print $1}' || true)"
if [[ "$actual" != "$wg_pin" ]]; then
  say "fetching official pinned wstunnel 10.5.2"
  tmp="$(mktemp)"
  trap 'rm -f "$tmp"' EXIT
  curl -fL --retry 3 --connect-timeout 15 -o "$tmp" "https://github.com/erebe/wstunnel/releases/download/v10.5.2/$wg_asset"
  [[ "$(sha256sum "$tmp" | awk '{print $1}')" == "$wg_pin" ]] || die "wstunnel checksum mismatch"
  install -m 755 "$tmp" /usr/local/bin/wstunnel
  rm -f "$tmp"
  trap - EXIT
fi

render() {
  local target="$1" mode="$2" tmp stamp
  tmp="$(mktemp "${target}.p11.XXXXXX")"
  cat > "$tmp"
  chmod "$mode" "$tmp"
  if [[ -f "$target" ]] && cmp -s "$tmp" "$target"; then rm -f "$tmp"; return 1; fi
  if [[ -f "$target" ]]; then
    stamp="$(date +%Y%m%d-%H%M%S)"
    cp -a "$target" "$BACKUP/$(basename "$target").$stamp"
    chmod go-rwx "$BACKUP/$(basename "$target").$stamp"
  fi
  mv -f "$tmp" "$target"
  return 0
}

chmod 700 /etc/wireguard
keyfile=/etc/wireguard/wg-eaidk.key
if [[ -s "$keyfile" ]]; then
  priv="$(tr -d '\r\n' < "$keyfile")"
elif [[ -s /etc/wireguard/wg-eaidk.conf ]]; then
  priv="$(awk -F= '/^[[:space:]]*PrivateKey[[:space:]]*=/{v=$2; gsub(/[[:space:]\r]/,"",v); print v; exit}' /etc/wireguard/wg-eaidk.conf)"
  [[ "$priv" =~ ^[A-Za-z0-9+/]{43}=$ ]] || priv=''
  if [[ -n "$priv" ]]; then printf '%s\n' "$priv" | render "$keyfile" 600 || true; fi
else
  priv=''
fi
if [[ -z "$priv" ]]; then
  (umask 077; wg genkey > "$keyfile")
  chmod 600 "$keyfile"
  priv="$(tr -d '\r\n' < "$keyfile")"
  say "generated independent cloud key (private key not displayed)"
fi
[[ "$priv" =~ ^[A-Za-z0-9+/]{43}=$ ]] || die "existing cloud private key is malformed"
[[ "$(stat -c '%a %U:%G' "$keyfile")" == '600 root:root' ]] || { chown root:root "$keyfile"; chmod 600 "$keyfile"; }
server_pub="$(printf '%s\n' "$priv" | wg pubkey)"
unset priv

if printf '%s\n' \
  '[Interface]' \
  "Address = $WG_ADDRESS" \
  "ListenPort = $WG_LISTEN_PORT" \
  "PrivateKey = $(cat "$keyfile")" \
  "MTU = $WG_MTU" \
  'SaveConfig = false' \
  '' \
  '[Peer]' \
  "PublicKey = $WG_BOARD_PUBLIC_KEY" \
  "AllowedIPs = $WG_BOARD_ADDRESS" | render /etc/wireguard/"$WG_IFACE".conf 600; then
  conf_changed=1
else
  conf_changed=0
fi

# A first install has no TLS material yet. Existing certificates are never replaced.
if [[ ! -s "$WG_TLS_CERT" || ! -s "$WG_TLS_KEY" ]]; then
  command -v openssl >/dev/null || die "openssl is needed to create first-install TLS material"
  install -d -m 700 "$(dirname -- "$WG_TLS_KEY")"
  umask 077
  openssl req -x509 -newkey rsa:3072 -sha256 -nodes -days 825 \
    -subj "/CN=$WG_TLS_SERVER_NAME" \
    -addext "subjectAltName=DNS:$WG_TLS_SERVER_NAME" \
    -addext 'basicConstraints=critical,CA:FALSE' \
    -addext 'keyUsage=critical,digitalSignature,keyEncipherment' \
    -addext 'extendedKeyUsage=serverAuth' \
    -keyout "$WG_TLS_KEY" -out "$WG_TLS_CERT" >/dev/null 2>&1
  chmod 600 "$WG_TLS_KEY"
  chmod 644 "$WG_TLS_CERT"
  say "created self-signed wstunnel certificate (WireGuard still authenticates the tunnel peer)"
fi

install -d -m 700 /var/lib/eaidk-wg
if [[ ! -f /var/lib/eaidk-wg/ip_forward_before ]]; then
  sysctl -n net.ipv4.ip_forward 2>/dev/null > /var/lib/eaidk-wg/ip_forward_before || echo 0 > /var/lib/eaidk-wg/ip_forward_before
fi
[[ "$(sysctl -n net.ipv4.ip_forward 2>/dev/null || echo 0)" == 1 ]] || sysctl -q -w net.ipv4.ip_forward=1
printf 'net.ipv4.ip_forward = 1\n' | render /etc/sysctl.d/99-wg-eaidk.conf 644 || true

systemd_ver="$(systemctl --version | awk 'NR==1{print $2}')"
if (( systemd_ver >= 254 )); then
  pace=$'Restart=always\nRestartSec=3\nRestartSteps=5\nRestartMaxDelaySec=60s'
else
  pace=$'Restart=always\nRestartSec=3'
fi
if printf '%s\n' \
  '[Unit]' \
  'Description=EAIDK P11 WireGuard WSS ingress on native IPv6' \
  'After=network-online.target' \
  'Wants=network-online.target' \
  'StartLimitIntervalSec=0' \
  '[Service]' \
  'Type=simple' \
  "ExecStart=/usr/local/bin/wstunnel server --log-lvl info --restrict-to 127.0.0.1:$WG_LISTEN_PORT wss://$WG_PUBLIC_ENDPOINT --tls-certificate $WG_TLS_CERT --tls-private-key $WG_TLS_KEY" \
  "$pace" \
  'TimeoutStopSec=10' \
  '[Install]' \
  'WantedBy=multi-user.target' | render /etc/systemd/system/wg-eaidk-wstunnel.service 644; then unit_changed=1; else unit_changed=0; fi

if printf '%s\n' \
  '[Unit]' \
  'Description=EAIDK P11 single-peer IPv4 forwarding and masquerade' \
  'After=network-online.target wg-quick@'"$WG_IFACE"'.service' \
  'Wants=network-online.target' \
  '[Service]' \
  'Type=oneshot' \
  'RemainAfterExit=yes' \
  'ExecStart=/usr/local/sbin/wg-eaidk-firewall.sh apply' \
  'ExecStop=/usr/local/sbin/wg-eaidk-firewall.sh remove' \
  '[Install]' \
  'WantedBy=multi-user.target' | render /etc/systemd/system/wg-eaidk-firewall.service 644; then unit_changed=1; fi

if [[ "$WG_PUBLIC_SSH_ENABLED" == 1 ]]; then
  if printf '%s\n' \
    '[Unit]' \
    'Description=EAIDK P11 public dual-stack SSH proxy socket' \
    '[Socket]' \
    "ListenStream=$WG_PUBLIC_SSH_PORT" \
    'BindIPv6Only=both' \
    'Backlog=64' \
    'KeepAlive=true' \
    'NoDelay=true' \
    'MaxConnections=128' \
    'MaxConnectionsPerSource=16' \
    'Service=wg-eaidk-ssh-proxy.service' \
    '[Install]' \
    'WantedBy=sockets.target' | render /etc/systemd/system/wg-eaidk-ssh-proxy.socket 644; then unit_changed=1; fi
  if printf '%s\n' \
    '[Unit]' \
    'Description=EAIDK P11 TCP proxy to the WireGuard-only board sshd' \
    'Requires=wg-eaidk-ssh-proxy.socket' \
    'After=wg-eaidk-ssh-proxy.socket wg-quick@'"$WG_IFACE"'.service' \
    'StartLimitIntervalSec=0' \
    '[Service]' \
    'Type=simple' \
    "ExecStart=/usr/lib/systemd/systemd-socket-proxyd --connections-max=$WG_SSH_CONNECTIONS_MAX --exit-idle-time=0 $WG_SSH_TARGET" \
    'Restart=on-failure' \
    'RestartSec=2' \
    '[Install]' \
    'WantedBy=multi-user.target' | render /etc/systemd/system/wg-eaidk-ssh-proxy.service 644; then unit_changed=1; fi
fi

systemctl daemon-reload
systemctl enable "wg-quick@$WG_IFACE.service" wg-eaidk-wstunnel.service wg-eaidk-firewall.service >/dev/null
if systemctl is-active --quiet "wg-quick@$WG_IFACE.service"; then
  if (( conf_changed )); then
    # wg accepts the stripped configuration through this root-only pipe; no
    # private-key copy is left on disk.
    wg syncconf "$WG_IFACE" <(wg-quick strip "$WG_IFACE")
  fi
  # wg syncconf updates peers but does not apply an MTU change.
  if [[ "$(cat "/sys/class/net/$WG_IFACE/mtu")" != "$WG_MTU" ]]; then
    ip link set dev "$WG_IFACE" mtu "$WG_MTU"
  fi
else
  systemctl reset-failed "wg-quick@$WG_IFACE.service" >/dev/null 2>&1 || true
  systemctl start "wg-quick@$WG_IFACE.service"
fi
if [[ "$(systemctl is-active wg-eaidk-wstunnel.service || true)" != active || "$unit_changed" == 1 ]]; then
  systemctl restart wg-eaidk-wstunnel.service
else
  systemctl start wg-eaidk-wstunnel.service
fi
systemctl restart wg-eaidk-firewall.service
if [[ "$WG_PUBLIC_SSH_ENABLED" == 1 ]]; then
  systemctl enable wg-eaidk-ssh-proxy.socket >/dev/null
  systemctl restart wg-eaidk-ssh-proxy.socket
else
  systemctl disable --now wg-eaidk-ssh-proxy.socket >/dev/null 2>&1 || true
fi

say "installed; cloud public key: $server_pub"
say "public TCP/$WG_PUBLIC_SSH_PORT is proxied only to $WG_SSH_TARGET when enabled"
say "check: sudo eaidk-wg status"
