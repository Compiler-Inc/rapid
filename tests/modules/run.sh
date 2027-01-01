#!/bin/bash
# In the root of a built tree on a build machine: tests/modules/run.sh [macos|ios] [options and names for link_modules].
P=macos; case $1 in macos|ios) P=$1; shift;; esac
v=$(sed -n 's/^#define SDK_IMG_VERSION \([0-9]*\)u.*/\1/p' sdk/sdk_image_format.h); more=(); [ $P = ios ] && more=(--platform ios-simulator)
[ -n "$SIMULATOR" ] && [ $P = ios ] && more+=(--simulator "$SIMULATOR")
SDK_DIR="${RAPID_SDK_DIR:-$PWD/sdk}"
cp -n "$SDK_DIR"/ios_sim_swift_sdk*.bin sdk/ 2> /dev/null || true
clang -std=c11 -O2 -Wall -Wextra -Werror tests/link_modules.c -o build/link_modules || exit 2
exec build/link_modules --rapidc "${RAPIDC:-compiler/rapidc_v6}" --sdk-table "${SDK_TABLE:-sdk/ios_sim_swift_sdk_full.bin}" --sdk-image "${RAPID_SDK_IMAGE:-$HOME/.cache/rapid/sdk-$P-format$v.img}" \
  --corpus tests/modules --cache "${RAPID_MODULES_CACHE:-$HOME/.cache/rapid/modules_cache}" "${more[@]}" "$@"
