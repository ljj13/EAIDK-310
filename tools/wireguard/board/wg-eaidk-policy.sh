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
  reason=wg-inactive
  systemctl is-active --quiet "$WG_UNIT" || return 1
  reason=wss-inactive
  systemctl is-active --quiet "$WSTUNNEL_UNIT" || return 1
  # A reply over the pinned interface already requires authenticated WG data.
  # Wall-clock steps or an old handshake alone must not disrupt a working path.
  reason=no-echo
  ping -4 -n -q -c1 -W2 -I "$IFACE" "$GW" >/dev/null 2>&1
}

policy_present() {
  nft list table $POLICY_TABLE >/dev/null 2>&1 || return 1
  ip rule show | grep -Fq "from $BOARD lookup $RT_NAME" || return 1
  ip rule show | grep -Eq "from all fwmark $MARK lookup ($RT_NAME|$TABLE_ID)" || return 1
  ip route show table "$TABLE_ID" | grep -q "^default dev $IFACE " || return 1
  ip route get 1.1.1.1 mark "$MARK" 2>/dev/null | grep -q "dev $IFACE table $RT_NAME" || return 1
  ip route get 192.168.84.3 mark "$MARK" 2>/dev/null | grep -q "dev $WAN table $RT_NAME" || return 1
}

# A stopped enabled service is different from an intentional disable/mask.
# systemd owns crash backoff (RestartSteps). Limit explicit start attempts too.
recover_unit() {
  local unit="$1" state file="$STATE_DIR/$1.start" last=0
  state="$(systemctl is-active "$unit" 2>/dev/null || true)"
  case "$state" in active|activating|reloading) return 0 ;; esac
  systemctl is-enabled --quiet "$unit" 2>/dev/null || return 0
  if [[ -s $file ]]; then read -r last < "$file"; fi
  (( now - last >= COOLDOWN || last == 0 )) || return 0
  printf '%s\n' "$now" > "$file"
  systemctl reset-failed "$unit" 2>/dev/null || true
  log "restarting $unit (was $state)"
  systemctl start --no-block "$unit" 2>/dev/null && attempts=$((attempts+1))
  return 0
}

# wstunnel can remain alive while its internal reconnect backoff has grown.
# Bound recovery time when an established peer goes stale, without a tight loop.
maybe_restart_stale_transport() {
  (( failures >= 3 && (last == 0 || now - last >= COOLDOWN) )) || return 0
  systemctl is-enabled --quiet "$WSTUNNEL_UNIT" || return 0
  last=$now
  # Do not restart into a bad certificate, unsynchronised clock or offline uplink.
  if ! timeout 6 openssl s_client -connect "$WG_PUBLIC_ENDPOINT" \
      -servername "$WG_TLS_SERVER_NAME" -verify_hostname "$WG_TLS_SERVER_NAME" \
      -verify_return_error -CAfile /etc/eaidk-wg/wss-ca.pem -no-CApath -no-CAstore \
      </dev/null >/dev/null 2>&1; then
    reason=tls-or-uplink
    log 'strict TLS preflight failed; suppressing transport restart'
    return 0
  fi
  log "data path failed; restarting $WSTUNNEL_UNIT (cooldown ${COOLDOWN}s)"
  systemctl restart --no-block "$WSTUNNEL_UNIT" 2>/dev/null && attempts=$((attempts+1))
  return 0
}

umask 077
mkdir -p "$STATE_DIR"
exec 9>"$STATE_DIR/guard.lock"
flock -w 12 9 || exit 1
read -r uptime _ < /proc/uptime
now=${uptime%%.*}
state="$STATE_DIR/guard.state"
failures=0 last=0 attempts=0 recovered=0 count=0 cause=none
if [[ -s $state ]]; then
  read -r failures last attempts recovered count cause < "$state"
fi
save_state() {
  printf '%s %s %s %s %s %s\n' "$failures" "$last" "$attempts" "$recovered" "$count" "$cause" > "$state.tmp"
  mv -f "$state.tmp" "$state"
}

case "$ACTION" in
  apply)
    healthy && sleep 1 && healthy || { log 'refusing to route without authenticated replies'; remove_policy; exit 1; }
    apply_policy
    log "active: IPv4 mark $MARK -> table $TABLE_ID via $IFACE"
    ;;
  remove|rollback)
    remove_policy
    log 'removed; public IPv4 uses the original main table'
    ;;
  guard)
    if healthy; then
      if policy_present; then
        if (( failures )); then failures=0; save_state; fi
        exit 0
      elif sleep 1 && healthy; then
        apply_policy
        policy_present || { remove_policy; exit 1; }
        if (( failures )); then recovered=$(date +%s); count=$((count+1)); fi
        failures=0
        save_state
        log "recovered: IPv4 mark $MARK -> table $TABLE_ID via $IFACE"
        exit 0
      else
        reason=unstable
      fi
    fi
    failures=$((failures+1))
    if (( failures >= 2 )) || [[ $reason == *-inactive ]]; then
      remove_policy
      if (( failures <= 2 )); then log "$reason: policy removed, original IPv4 routing restored"; fi
    fi
    if [[ $reason == *-inactive ]]; then
      recover_unit "$WG_UNIT"
      recover_unit "$WSTUNNEL_UNIT"
    elif [[ $reason == no-echo ]]; then
      maybe_restart_stale_transport
    fi
    if [[ $cause != tls-or-uplink || $reason != no-echo || $last == "$now" ]]; then cause=$reason; fi
    save_state
    ;;
  *)
    echo "usage: $0 apply|remove|guard" >&2
    exit 2
    ;;
esac
