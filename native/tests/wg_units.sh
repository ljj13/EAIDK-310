#!/bin/bash
# Offline check only; no daemon-reload or installation into the running system.
set -euo pipefail
root=$(mktemp -d)
trap 'rm -rf -- "$root"' EXIT
units=$root/etc/systemd/system
install -Dm755 "$1" "$root/usr/local/bin/eaidk"
mkdir -p "$units"
cp native/applets/wg/{board,server}/wg-eaidk-* "$units/"
for target in sysinit basic shutdown timers sockets paths network-online multi-user; do
    printf '[Unit]\nDescription=fixture\n' > "$units/$target.target"
done
for key in OnBootSec OnUnitActiveSec AccuracySec Persistent Unit; do
    value=$(grep "^$key=" "$units/wg-eaidk-policy.timer")
    grep -Fq "'$value'" tools/wireguard/install-board.sh
done
systemd-analyze --root="$root" verify wg-eaidk-policy.timer wg-eaidk-policy.service wg-eaidk-firewall.service
