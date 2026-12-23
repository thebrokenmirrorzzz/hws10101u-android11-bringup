#!/usr/bin/env bash
# Reuse the same product and output directory for full and module builds.
set -eo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../../.."
export OUT_DIR=out
unset OUT_DIR_COMMON_BASE

jobs=${JOBS:-4}
if [[ ! $jobs =~ ^[1-9][0-9]*$ ]]; then
    printf 'JOBS must be a positive integer\n' >&2
    exit 2
fi
if (( $# == 0 )); then
    set -- droid bootimage systemimage
fi

source build/envsetup.sh
lunch lineage_hws10101u-userdebug
m -j"$jobs" "$@"
