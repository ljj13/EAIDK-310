#!/bin/bash
# Exercise the actual policy script without privileges, services or network.
set -euo pipefail
policy=$(realpath "$(dirname "$0")/board/wg-eaidk-policy.sh")
d=$(mktemp -d)
trap 'rm -rf -- "$d"' EXIT
cd "$d"
export PATH="$d:$PATH" WG_STATE_DIR="$d/state" RT_TABLES_FILE="$d/routes" EAIDK_WG_CONFIG=/dev/null
export WG_ADDRESS=10.66.0.2/24 WG_WAN_GATEWAY=192.0.2.1 WG_TLS_SERVER_NAME=test.internal WG_PUBLIC_ENDPOINT='[::1]:443'
cat > stub <<'EOF'
#!/bin/bash
case ${0##*/} in
 systemctl)
  case $1 in
   is-active) [[ ! -f stopped ]] && { echo active; exit 0; }; echo inactive; exit 3 ;;
   is-enabled) [[ ! -f disabled ]] ;;
   start|restart) echo "$1" >> actions ;;
  esac ;;
 openssl) [[ "$*" == *'-verify_return_error'* && ! -f badtls ]] ;;
 ping) [[ "$*" == *'-I wg-eaidk 10.66.0.1' && ! -f loss ]] ;;
 nft) case $1 in list) test -f up ;; delete) rm -f up ;; -f) touch up ;; esac ;;
 ip) case "$*" in
   'rule del'*) exit 2 ;;
   'rule show') echo 'from 10.66.0.2 lookup wgexit'; echo 'from all fwmark 0x66 lookup wgexit' ;;
   'route show'*) echo 'default dev wg-eaidk scope link' ;;
   'route get 1.'*) echo 'dev wg-eaidk table wgexit' ;;
   'route get 192.'*) echo 'dev eth0 table wgexit' ;;
  esac ;;
 wg) echo unexpected >> actions; exit 1 ;;
esac
EOF
chmod +x stub
for cmd in ip systemctl ping openssl nft wg; do ln -s stub "$cmd"; done
guard() { bash "$policy" guard; }
guard; test -e up
touch loss
guard; test -e up
guard; test ! -e up
touch badtls
guard; grep -q tls-or-uplink state/guard.state; test ! -e actions
rm badtls
guard; test ! -e actions
sed -i -E 's/^([0-9]+) [0-9]+ /\1 0 /' state/guard.state
guard & first=$!
guard; wait "$first"
[[ $(cat actions) == restart ]]
rm loss
guard; test -e up; grep -Eq '^0 [0-9]+ 1 [1-9][0-9]* 1 no-echo$' state/guard.state
touch stopped disabled
guard; test ! -e up; [[ $(cat actions) == restart ]]
rm disabled
guard; guard; [[ $(grep -cx start actions) == 2 ]]
echo 'PASS: hysteresis TLS concurrent cooldown recovery disabled units'
