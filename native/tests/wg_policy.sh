#!/bin/bash
set -euo pipefail
[[ $EUID == 0 && ! /proc/self/ns/net -ef /proc/1/ns/net ]]
[[ $(ip -o link show | wc -l) == 1 ]]
ip link set lo up
for dev in eth0 wg-eaidk; do
    ip link add "$dev" type dummy
    ip link set "$dev" up
done
ip link set wg-eaidk mtu 1280
ip addr add 192.0.2.2/24 dev eth0
ip addr add 10.66.0.2/24 dev wg-eaidk
ip route add default via 192.0.2.1 dev eth0
ip rule add pref 100 fwmark 0x77 lookup 77
nft add table inet unrelated
"$@" "$PWD/tools/wireguard/board/nft-wg-policy.nft"
ip -N rule show | grep -F 'fwmark 0x77 lookup 77'
nft list table inet unrelated
[[ $(ip -N rule show | wc -l) == 4 ]]
[[ $(ip route show table 66) == '' ]]
