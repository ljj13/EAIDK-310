#!/usr/bin/env bash
# Operate only on a verified Full build. Do not trigger a rebuild on removal.
set -euo pipefail
cd "$(dirname "$0")/.."
export EAIDK_HOME=${EAIDK_HOME:-$HOME/eaidk310}
build=$EAIDK_HOME/build/native/arm64-Full
exec 9<"$build/.lock"
flock -s -w 30 9
case ${1:-} in
    install|uninstall)
        python3 -B native/staging.py "$1" "$build" ;;
    package)
        revision=$(git rev-parse HEAD)
        epoch=$(git log -1 --format=%ct HEAD)
        [[ -z $(git status --porcelain -- native tools/toolchain LICENSE) ]] || {
            echo 'Packaging requires clean native and toolchain sources' >&2; exit 1; }
        source tools/toolchain/env.sh
        python3 -B native/package.py "$build" "$revision" \
            "${PACKAGE_DIR:-$EAIDK_HOME/build/native/candidate-$revision}" --epoch "$epoch" ;;
    *) exit 2 ;;
esac
