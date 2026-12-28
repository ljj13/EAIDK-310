#!/bin/bash
# P11 dedicated IPv4 forwarding/NAT for the single authorised board peer.
# Owns only table inet wg_eaidk. Never flushes or reloads other firewall state.
set -euo pipefail
ACTION="${1:-apply}"
ENV_FILE="${EAIDK_WG_CONFIG:-/etc/eaidk-wg/server.env}"
if [ -r "$ENV_FILE" ]; then
  set -a
  # Root-owned install configuration: variable assignments and comments only.
  . "$ENV_FILE"
  set +a
fi
IFACE="${WG_IFACE:-wg-eaidk}"
WAN="${WG_WAN:-eth0}"
PEER_CIDR="${WG_BOARD_ADDRESS:-10.66.0.2/32}"
PEER_IP="${PEER_CIDR%/*}"
[[ "$PEER_CIDR" =~ ^10\.66\.0\.[0-9]+/32$ ]] || { echo 'peer must be a single /32' >&2; exit 1; }
[[ "$IFACE" =~ ^[a-zA-Z0-9_.-]+$ && "$WAN" =~ ^[a-zA-Z0-9_.-]+$ ]] || { echo 'invalid interface name' >&2; exit 1; }

if [ "$ACTION" = remove ]; then
  nft delete table inet wg_eaidk 2>/dev/null || true
  exit 0
fi
[[ "$ACTION" = apply ]] || { echo "usage: $0 apply|remove" >&2; exit 2; }

nft delete table inet wg_eaidk 2>/dev/null || true
nft -f - << EOF
table inet wg_eaidk {
  chain forward {
    type filter hook forward priority filter; policy accept;
    iifname "$IFACE" ip saddr $PEER_IP ip daddr { 10.0.0.0/8, 100.64.0.0/10, 169.254.0.0/16, 172.16.0.0/12, 192.168.0.0/16 } counter drop
    iifname "$IFACE" ip saddr != $PEER_IP counter drop
    iifname "$IFACE" oifname "$WAN" ip saddr $PEER_IP counter accept
    iifname "$WAN" oifname "$IFACE" ct state established,related counter accept
  }
  chain postrouting {
    type nat hook postrouting priority srcnat; policy accept;
    iifname "$IFACE" oifname "$WAN" ip saddr $PEER_IP counter masquerade
  }
}
EOF
printf 'wg-eaidk-firewall: applied (peer %s, %s -> %s)\n' "$PEER_CIDR" "$IFACE" "$WAN"
