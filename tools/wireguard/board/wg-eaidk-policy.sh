#!/bin/bash
# P11: explicitly selected IPv4 egress over WireGuard, with fail-open to main.
# Usage: wg-eaidk-policy.sh apply|remove|guard
# Only owns table inet wg_eaidk_policy, routing table 66, and its two rules.
set -euo pipefail

ACTION="${1:-guard}"
SCRIPT_DIR="$(cd -- "$(dirname -- "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
ENV_FILE="${EAIDK_WG_CONFIG:-/etc/eaidk-wg/board.env}"
if [ -r "$ENV_FILE" ]; then
  set -a
  # Root-owned install configuration: variable assignments and comments only.
  . "$ENV_FILE"
  set +a
fi
IFACE="${WG_IFACE:-wg-eaidk}"
WSTUNNEL_UNIT="${WG_WSTUNNEL_UNIT:-wg-eaidk-wstunnel.service}"
WG_UNIT="${WG_UNIT:-wg-quick@${IFACE}.service}"
WAN="${WG_WAN:-eth0}"
GW="${WG_GATEWAY:-10.66.0.1}"
BOARD="${WG_BOARD_IP:-${WG_ADDRESS%%/*}}"
BOARD="${BOARD:-10.66.0.2}"
NET="${WG_SUBNET:-10.66.0.0/24}"
TABLE_ID="${WG_TABLE_ID:-66}"
MARK="${WG_MARK:-0x66}"
MAX_AGE="${WG_MAX_HANDSHAKE_AGE:-180}"
COOLDOWN="${WG_TRANSPORT_RESTART_COOLDOWN:-90}"
STATE_DIR="${WG_STATE_DIR:-/run/eaidk-wg}"
RT_TABLES="${RT_TABLES_FILE:-/etc/iproute2/rt_tables}"
RT_NAME="wgexit"
POLICY_TABLE="inet wg_eaidk_policy"

log() { printf '%s\n' "wg-eaidk-policy: $*"; }

ensure_rt_name() {
  if [ -w "$RT_TABLES" ] && ! awk -v id="$TABLE_ID" -v name="$RT_NAME" '$1==id && $2==name{ok=1} END{exit !ok}' "$RT_TABLES"; then
    printf '%s %s # EAIDK P11 IPv4 egress\n' "$TABLE_ID" "$RT_NAME" >> "$RT_TABLES"
  fi
}

remove_policy() {
  # Remove only our mark/source rules. Never touch main, Tailscale or ShellCrash.
  for pref in 90 100; do
    while ip rule del pref "$pref" lookup "$TABLE_ID" 2>/dev/null; do :; done
  done
  nft delete table $POLICY_TABLE 2>/dev/null || true
  # Table 66 is dedicated to this gateway; flushing it restores main routing.
  ip route flush table "$TABLE_ID" 2>/dev/null || true
}

apply_policy() {
  ensure_rt_name
  local wan_gw="${WG_WAN_GATEWAY:-}"
  if [ -z "$wan_gw" ]; then
    wan_gw="$(ip -4 route show default dev "$WAN" | awk '{for(i=1;i<=NF;i++) if($i=="via"){print $(i+1); exit}}')"
  fi
  [[ "$wan_gw" =~ ^[0-9.]+$ ]] || { log "no IPv4 gateway on $WAN"; return 1; }
  nft delete table $POLICY_TABLE 2>/dev/null || true
  nft -f "$SCRIPT_DIR/nft-wg-policy.nft"
  ip route replace default dev "$IFACE" table "$TABLE_ID"
  ip route replace "$NET" dev "$IFACE" table "$TABLE_ID"
  ip route replace "$GW/32" dev "$IFACE" table "$TABLE_ID"
  ip route replace 100.64.0.0/10 via "$wan_gw" dev "$WAN" table "$TABLE_ID"
  ip route replace 169.254.0.0/16 dev "$WAN" scope link table "$TABLE_ID"
  ip route replace 172.16.0.0/12 via "$wan_gw" dev "$WAN" table "$TABLE_ID"
  ip route replace 192.168.0.0/16 via "$wan_gw" dev "$WAN" table "$TABLE_ID"
  while ip rule del pref 90 lookup "$TABLE_ID" 2>/dev/null; do :; done
  while ip rule del pref 100 lookup "$TABLE_ID" 2>/dev/null; do :; done
  ip rule add pref 90 from "$BOARD" lookup "$TABLE_ID"
  ip rule add pref 100 fwmark "$MARK" lookup "$TABLE_ID"
}

healthy() {
  systemctl is-active --quiet "$WG_UNIT" || return 1
  systemctl is-active --quiet "$WSTUNNEL_UNIT" || return 1
  local stamp now
  stamp="$(wg show "$IFACE" latest-handshakes 2>/dev/null | awk 'NR==1 {print $2}')"
  [[ "$stamp" =~ ^[0-9]+$ ]] || return 1
  now="$(date +%s)"
  (( stamp > 0 && now - stamp <= MAX_AGE ))
}

policy_present() {
  nft list table $POLICY_TABLE >/dev/null 2>&1 || return 1
  ip rule show | grep -Eq "from all fwmark $MARK lookup ($RT_NAME|$TABLE_ID)" || return 1
  ip route show table "$TABLE_ID" | grep -q "^default dev $IFACE " || return 1
  ip route get 1.1.1.1 mark "$MARK" 2>/dev/null | grep -q "dev $IFACE table $RT_NAME" || return 1
  ip route get 192.168.84.3 mark "$MARK" 2>/dev/null | grep -q "dev $WAN table $RT_NAME" || return 1
}

# A stopped enabled service is different from an intentional disable/mask.
# systemd owns crash backoff (RestartSteps); this is only a 30 s supervision tick.
recover_unit() {
  local unit="$1" state
  state="$(systemctl is-active "$unit" 2>/dev/null || true)"
  case "$state" in active|activating|reloading) return 0 ;; esac
  systemctl is-enabled --quiet "$unit" 2>/dev/null || return 0
  systemctl reset-failed "$unit" 2>/dev/null || true
  log "restarting $unit (was $state)"
  systemctl start --no-block "$unit" 2>/dev/null || true
}

# wstunnel can remain alive while its internal reconnect backoff has grown.
# Bound recovery time when an established peer goes stale, without a tight loop.
maybe_restart_stale_transport() {
  local stamp now last=0 state_file="$STATE_DIR/transport-restart.stamp"
  systemctl is-active --quiet "$WG_UNIT" || return 0
  systemctl is-active --quiet "$WSTUNNEL_UNIT" || return 0
  stamp="$(wg show "$IFACE" latest-handshakes 2>/dev/null | awk 'NR==1 {print $2}')"
  [[ "$stamp" =~ ^[0-9]+$ ]] && (( stamp > 0 )) || return 0
  now="$(date +%s)"
  (( now - stamp > MAX_AGE )) || return 0
  if [[ -r "$state_file" ]]; then
    last="$(<"$state_file")"
    [[ "$last" =~ ^[0-9]+$ ]] || last=0
  fi
  (( now - last >= COOLDOWN )) || return 0
  mkdir -p "$STATE_DIR"
  printf '%s\n' "$now" > "$state_file.tmp.$$"
  mv "$state_file.tmp.$$" "$state_file"
  log "handshake stale; restarting $WSTUNNEL_UNIT (cooldown ${COOLDOWN}s)"
  systemctl restart --no-block "$WSTUNNEL_UNIT" 2>/dev/null || true
}

case "$ACTION" in
  apply)
    healthy || { log 'refusing to route without a fresh handshake'; remove_policy; exit 1; }
    apply_policy
    log "active: IPv4 mark $MARK -> table $TABLE_ID via $IFACE"
    ;;
  remove|rollback)
    remove_policy
    log 'removed; public IPv4 uses the original main table'
    ;;
  guard)
    wg_was_active="$(systemctl is-active "$WG_UNIT" 2>/dev/null || true)"
    transport_was_active="$(systemctl is-active "$WSTUNNEL_UNIT" 2>/dev/null || true)"
    recover_unit "$WG_UNIT"
    recover_unit "$WSTUNNEL_UNIT"
    if [[ "$wg_was_active" == active && "$transport_was_active" == active ]]; then
      maybe_restart_stale_transport
    fi
    if healthy; then
      if policy_present; then
        log 'healthy; policy already active'
      else
        apply_policy
        log "recovered: IPv4 mark $MARK -> table $TABLE_ID via $IFACE"
      fi
    else
      remove_policy
      log 'tunnel unavailable; policy removed, original IPv4 routing restored'
    fi
    ;;
  *)
    echo "usage: $0 apply|remove|guard" >&2
    exit 2
    ;;
esac
