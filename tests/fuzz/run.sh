#!/bin/bash
# run.sh [arguments of tests/fuzz.c]   in a tree on a machine with an SDK image: builds the compiler with sanitizers beside the
# plain one, and the fuzzer. PLAIN=1 takes the plain compiler. MODE=5 is language mode 5. IMAGE names the image.
cd "$(dirname "$0")/../.." || exit 1
# It runs only on a test machine, which has lanes with limits: never on a laptop where people work.
[ -x "${RAPID_MINI_LANE:-$HOME/.cache/rapid/bin/mini-lane}" ] || { echo "run.sh: this is not a test machine"; exit 2; }
V=$(sed -n 's/^#define SDK_IMG_VERSION \([0-9]*\)u.*/\1/p' sdk/sdk_image_format.h); I=${IMAGE:-${RAPID_SDK_IMAGE:-$HOME/.cache/rapid/sdk-macos-format$V.img}}
B=build/fuzz; mkdir -p $B; R=$B/rapidc_san
if [ -n "$PLAIN" ]; then R=compiler/rapidc_v6; elif [ -z "$KEEP" ]; then
  cp -p compiler/rapidc_v6 $B/plain 2>/dev/null; make SAN=1 -j8 compiler/rapidc_v6 > $B/make.log 2>&1 || { grep -m8 error $B/make.log; exit 1; }
  mv compiler/rapidc_v6 $R; [ -f $B/plain ] && mv $B/plain compiler/rapidc_v6 && echo build/obj > build/flavor; fi
clang -std=c11 -O2 -Wall -Wextra -Werror tests/fuzz.c -o $B/fuzz || exit 1
exec $B/fuzz --rapidc $R --work $B/work "$@" -- --target macos --minos 26.0 --sdk 27.3 --sdk-table "$PWD/sdk/ios_sim_swift_sdk_full.bin" \
  --sdk-image "$I" -sdk "$(xcrun --show-sdk-path)" -swift-version "${MODE:-6}" -enable-testing -parse-as-library --one=only --one-open=all
