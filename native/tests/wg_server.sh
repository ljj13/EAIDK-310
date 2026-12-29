#!/bin/bash
set -euo pipefail
[[ $EUID == 0 && ! /proc/self/ns/net -ef /proc/1/ns/net ]]
[[ $(ip -o link show | wc -l) == 1 ]]
nft add table inet unrelated
EAIDK_WG_CONFIG=/dev/null bash tools/wireguard/server/wg-eaidk-firewall.sh apply
"$@"
nft list table inet unrelated
