#!/bin/bash
# P11 board installer: native IPv6 WSS -> local UDP -> kernel WireGuard ->
# mark-selected IPv4 egress. Idempotent; never changes kernel, boot chain,
# Tailscale, ShellCrash, main routing table, or unrelated firewall tables.
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "$0")" && pwd)"
ENV_FILE="${EAIDK_WG_CONFIG:-/etc/eaidk-wg/board.env}"
LIB=/usr/local/lib/eaidk-wg
BACKUP=/var/backups/eaidk-wg

say() { printf '[p11-board] %s\n' "$*"; }
die() { printf '[p11-board] ERROR: %s\n' "$*" >&2; exit 1; }
[[ $EUID -eq 0 ]] || die "run as root"

# The board manager belongs to Native Full, not to transport provisioning.
[[ -f /usr/local/bin/eaidk && -x /usr/local/bin/eaidk &&
   /usr/local/sbin/eaidk-wg -ef /usr/local/bin/eaidk &&
   $(stat -Lc '%u:%a' /usr/local/bin/eaidk) =~ ^0:7[05][05]$ ]] ||
  die 'install and verify Native Full with its eaidk-wg alias first'
version=$(/usr/local/bin/eaidk --version) || die 'native manager unavailable'
[[ $version == 'eaidk '*" Full "* ]] || die 'Native Full required'

if [[ ! -f "$ENV_FILE" ]]; then
  install -d -m 700 /etc/eaidk-wg
  install -m 600 "$SCRIPT_DIR/examples/board.env.example" "$ENV_FILE"
  die "created $ENV_FILE from the example; fill it in and rerun"
fi
# shellcheck disable=SC1090
source "$ENV_FILE"

need_pkgs=()
for cmd in wg wg-quick ip nft systemctl curl sha256sum awk sed grep readlink mktemp ping openssl flock timeout; do
  command -v "$cmd" >/dev/null 2>&1 && continue
  case "$cmd" in
    wg|wg-quick) need_pkgs+=(wireguard-tools) ;;
    ip) need_pkgs+=(iproute2) ;;
    nft) need_pkgs+=(nftables) ;;
    curl) need_pkgs+=(curl) ;;
    ping) need_pkgs+=(iputils-ping) ;;
    openssl) need_pkgs+=(openssl) ;;
    flock) need_pkgs+=(util-linux) ;;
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
WG_MTU="${WG_MTU:-1280}"
WG_SERVER_TUNNEL_ADDRESS="${WG_SERVER_TUNNEL_ADDRESS:-10.66.0.1/32}"
WG_SERVER_PUBLIC_KEY="${WG_SERVER_PUBLIC_KEY:-}"
WG_PUBLIC_ENDPOINT="${WG_PUBLIC_ENDPOINT:-}"
WG_TLS_SERVER_NAME="${WG_TLS_SERVER_NAME:-eaidk-wg.internal}"
WG_LISTEN_PORT="${WG_LISTEN_PORT:-51820}"
WG_LOCAL_UDP_PORT="${WG_LOCAL_UDP_PORT:-51819}"
WG_KEEPALIVE="${WG_KEEPALIVE:-25}"
WG_NETWORK="${WG_NETWORK:-10.66.0.0/24}"
WG_WAN="${WG_WAN:-eth0}"
WG_GATEWAY="${WG_GATEWAY:-10.66.0.1}"
WG_TABLE_ID="${WG_TABLE_ID:-66}"
WG_MARK="${WG_MARK:-0x66}"
WG_MAX_HANDSHAKE_AGE="${WG_MAX_HANDSHAKE_AGE:-180}"

[[ "$WG_IFACE" =~ ^[a-zA-Z0-9_.-]{1,15}$ ]] || die "invalid WG_IFACE"
[[ "$WG_ADDRESS" =~ ^10\.66\.0\.2/[0-9]+$ ]] || die "WG_ADDRESS must be board tunnel address"
[[ "$WG_SERVER_TUNNEL_ADDRESS" =~ ^10\.66\.0\.1/32$ ]] || die "server tunnel address must be /32"
[[ "$WG_SERVER_PUBLIC_KEY" =~ ^[A-Za-z0-9+/]{43}=$ && "$WG_SERVER_PUBLIC_KEY" != REPLACE* ]] || die "set WG_SERVER_PUBLIC_KEY to the server public key"
[[ "$WG_PUBLIC_ENDPOINT" =~ ^\[[0-9a-fA-F:]+\]:[0-9]+$ ]] || die "WG_PUBLIC_ENDPOINT must be a bracketed native IPv6 literal"
[[ "$WG_WAN" =~ ^[a-zA-Z0-9_.-]+$ ]] || die "invalid WG_WAN"
[[ "$WG_TABLE_ID" =~ ^[1-9][0-9]*$ ]] || die "invalid WG_TABLE_ID"
[[ "$WG_MARK" =~ ^0x[0-9a-fA-F]+$ ]] || die "invalid WG_MARK"
[[ "$WG_LOCAL_UDP_PORT" =~ ^[0-9]+$ && "$WG_LISTEN_PORT" =~ ^[0-9]+$ ]] || die "invalid UDP port"
for n in WG_MTU WG_KEEPALIVE WG_MAX_HANDSHAKE_AGE; do [[ "${!n}" =~ ^[1-9][0-9]*$ ]] || die "invalid $n"; done
WG_NETWORK="${WG_NETWORK:-10.66.0.0/24}"
export WG_IFACE WG_ADDRESS WG_MTU WG_SERVER_TUNNEL_ADDRESS WG_SERVER_PUBLIC_KEY WG_PUBLIC_ENDPOINT WG_TLS_SERVER_NAME WG_LISTEN_PORT WG_LOCAL_UDP_PORT WG_KEEPALIVE WG_NETWORK WG_WAN WG_GATEWAY WG_TABLE_ID WG_MARK WG_MAX_HANDSHAKE_AGE

[[ $WG_TLS_SERVER_NAME =~ ^[a-zA-Z0-9.-]+$ ]] || die 'invalid TLS name'
ca=/etc/eaidk-wg/wss-ca.pem
[[ -f $ca && ! -L $ca && $(stat -c '%u:%a' "$ca") =~ ^0:(600|644)$ ]] || die 'install the dedicated public CA as root first'
openssl x509 -in "$ca" -noout -checkend 2592000 || die 'CA unreadable or expiring'
install -d -m 700 /etc/eaidk-wg /etc/wireguard "$BACKUP" /etc/eaidk-wg/empty-trust
install -d -m 755 "$LIB"
install -m 644 "$SCRIPT_DIR/board/nft-wg-policy.nft" "$LIB/nft-wg-policy.nft"
printf 'board\n' > /etc/eaidk-wg/role
chmod 644 /etc/eaidk-wg/role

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

# Rendering a changed file creates a root-only backup; identical reruns are no-ops.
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
elif [[ -s /etc/wireguard/board.key ]]; then
  priv="$(tr -d '\r\n' < /etc/wireguard/board.key)"
  printf '%s\n' "$priv" | render "$keyfile" 600 || true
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
  say "generated independent board key (private key not displayed)"
fi
[[ "$priv" =~ ^[A-Za-z0-9+/]{43}=$ ]] || die "existing board private key is malformed"
[[ "$(stat -c '%a %U:%G' "$keyfile")" == '600 root:root' ]] || { chown root:root "$keyfile"; chmod 600 "$keyfile"; }
board_pub="$(printf '%s\n' "$priv" | wg pubkey)"
unset priv

conf_tmp_note=''
if printf '%s\n' \
  '[Interface]' \
  "Address = $WG_ADDRESS" \
  "PrivateKey = $(cat "$keyfile")" \
  "MTU = $WG_MTU" \
  'Table = off' \
  '' \
  '[Peer]' \
  "PublicKey = $WG_SERVER_PUBLIC_KEY" \
  "Endpoint = 127.0.0.1:$WG_LOCAL_UDP_PORT" \
  'AllowedIPs = 0.0.0.0/0' \
  "PersistentKeepalive = $WG_KEEPALIVE" | render /etc/wireguard/"$WG_IFACE".conf 600; then
  conf_changed=1
else
  conf_changed=0
fi

systemd_ver="$(systemctl --version | awk 'NR==1{print $2}')"
if (( systemd_ver >= 254 )); then
  pace=$'Restart=always\nRestartSec=3\nRestartSteps=5\nRestartMaxDelaySec=60s'
else
  pace=$'Restart=always\nRestartSec=3'
fi
if printf '%s\n' \
  '[Unit]' \
  'Description=EAIDK P11 native IPv6 WSS to local WireGuard UDP' \
  'After=network-online.target time-sync.target' \
  'Wants=network-online.target' \
  'StartLimitIntervalSec=0' \
  '[Service]' \
  'Type=simple' \
  'Environment=SSL_CERT_FILE=/etc/eaidk-wg/wss-ca.pem SSL_CERT_DIR=/etc/eaidk-wg/empty-trust' \
  'UnsetEnvironment=SSLKEYLOGFILE' \
  'ExecStartPre=/usr/bin/test -s /etc/eaidk-wg/wss-ca.pem' \
  "ExecStart=/usr/local/bin/wstunnel client --log-lvl info -L udp://127.0.0.1:$WG_LOCAL_UDP_PORT:127.0.0.1:$WG_LISTEN_PORT wss://$WG_PUBLIC_ENDPOINT --tls-sni-override $WG_TLS_SERVER_NAME --tls-verify-certificate" \
  "$pace" \
  'TimeoutStopSec=10' \
  '[Install]' \
  'WantedBy=multi-user.target' | render /etc/systemd/system/wg-eaidk-wstunnel.service 644; then unit_changed=1; else unit_changed=0; fi

if printf '%s\n' \
  '[Unit]' \
  'Description=EAIDK P11 IPv4 egress selection and fail-open supervisor' \
  'After=wg-quick@'"$WG_IFACE"'.service wg-eaidk-wstunnel.service' \
  '[Service]' \
  'Type=oneshot' \
  'ExecStart=/usr/local/sbin/eaidk-wg policy guard' | render /etc/systemd/system/wg-eaidk-policy.service 644; then unit_changed=1; fi
if printf '%s\n' \
  '[Unit]' \
  'Description=Supervise EAIDK P11 WireGuard and restore main-table IPv4 on failure' \
  '[Timer]' \
  'OnBootSec=20s' \
  'OnUnitActiveSec=15s' \
  'AccuracySec=1s' \
  'Persistent=true' \
  'Unit=wg-eaidk-policy.service' \
  '[Install]' \
  'WantedBy=timers.target' | render /etc/systemd/system/wg-eaidk-policy.timer 644; then unit_changed=1; fi

systemctl daemon-reload
# Ad-hoc earlier policy units are superseded; never leave duplicate rule writers.
for old in wg-eaidk-policy-oneshot.service; do
  systemctl disable "$old" >/dev/null 2>&1 || true
  rm -f "/etc/systemd/system/$old" "/etc/systemd/system/$WG_IFACE.service.wants/$old"
done
systemctl enable "wg-quick@$WG_IFACE.service" wg-eaidk-wstunnel.service wg-eaidk-policy.timer >/dev/null

if [[ "$(systemctl is-active wg-eaidk-wstunnel.service || true)" != active || "$unit_changed" == 1 ]]; then
  systemctl restart wg-eaidk-wstunnel.service
else
  systemctl start wg-eaidk-wstunnel.service
fi
if ! systemctl is-active --quiet "wg-quick@$WG_IFACE.service"; then
  if ip link show dev "$WG_IFACE" >/dev/null 2>&1; then
    # An ad-hoc `wg-quick up` predates systemd ownership. Recreate under systemd.
    ip link delete dev "$WG_IFACE"
  fi
  systemctl reset-failed "wg-quick@$WG_IFACE.service" >/dev/null 2>&1 || true
  systemctl start "wg-quick@$WG_IFACE.service"
elif (( conf_changed )); then
  # wg accepts the stripped configuration through this root-only pipe; no
  # private-key copy is left on disk.
  wg syncconf "$WG_IFACE" <(wg-quick strip "$WG_IFACE")
fi
systemctl restart wg-eaidk-policy.timer
systemctl start wg-eaidk-policy.service

say "installed; board public key: $board_pub"
say "check: sudo eaidk-wg status"
