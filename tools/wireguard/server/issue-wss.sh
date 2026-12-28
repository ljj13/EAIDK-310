#!/bin/bash
# Dedicated WSS issuer. Run on the server only. Never export the CA key.
set -euo pipefail
umask 077
[[ $EUID == 0 ]] || exit 1
cd / || exit 1
base=/etc/eaidk-wg/pki
name=${2:-eaidk-wg.internal}
[[ $# == 2 && $name =~ ^[a-zA-Z0-9.-]+$ && $name == *.* ]] || { echo 'usage: issue-wss.sh init|rotate DNS-name' >&2; exit 2; }
case "$1" in init|rotate) ;; *) exit 2;; esac
install -d -m 700 "$base"
cd "$base"
exec 9>.lock
flock -n 9 || exit 1
stage=$(mktemp -d .stage-XXXXXXXX)
trap 'rm -rf -- "$stage"; rm -f -- .current-new' EXIT
if [[ ! -e issuer ]]; then
  [[ $1 == init && ! -e current && ! -L current ]] || exit 1
  mkdir "$stage/issuer"
  openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -sha256 -days 3650 \
    -subj '/CN=EAIDK dedicated WSS CA' -addext 'basicConstraints=critical,CA:TRUE,pathlen:0' \
    -addext 'keyUsage=critical,keyCertSign,cRLSign' \
    -keyout "$stage/issuer/ca.key" -out "$stage/issuer/ca.pem"
  mv -T "$stage/issuer" issuer
fi
check() {
  openssl verify -trusted issuer/ca.pem -purpose sslserver -verify_hostname "$name" "$1/server.pem"
  openssl x509 -in "$1/server.pem" -noout -ext subjectAltName | grep -Fxq "    DNS:$name"
  openssl x509 -in "$1/server.pem" -noout -checkend 2592000
  cmp <(openssl x509 -in "$1/server.pem" -pubkey -noout) <(openssl pkey -in "$1/server.key" -pubout)
}
if [[ $1 == init && -L current ]]; then
  check current
  exit 0
fi
[[ $1 == init || -L current ]] || exit 1
openssl x509 -in issuer/ca.pem -noout -checkend 34560000
openssl req -new -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -sha256 \
  -subj "/CN=$name" -keyout "$stage/server.key" -out "$stage/request"
printf '%s\n' 'basicConstraints=critical,CA:FALSE' 'keyUsage=critical,digitalSignature' \
  'extendedKeyUsage=serverAuth' "subjectAltName=DNS:$name" > "$stage/ext"
openssl x509 -req -in "$stage/request" -CA issuer/ca.pem -CAkey issuer/ca.key \
  -sha256 -days 365 -set_serial "0x$(openssl rand -hex 16)" -extfile "$stage/ext" -out "$stage/server.pem"
rm "$stage/request" "$stage/ext"
check "$stage"
leaf="leaf-${stage#.stage-}"
mv -T "$stage" "$leaf"
ln -s "$leaf" .current-new
mv -Tf .current-new current
printf 'Current leaf: %s; restart the dedicated WSS service to activate.\n' "$leaf"
