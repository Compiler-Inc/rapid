#!/bin/bash
# compare.sh <folder>   in a source tree that is built: compiles the cases here with -g by the stock compiler and by ours
# and compares the line tables of the two (tests/debug_diff.c). Then the debug information of ours is checked, and that
# -g changes no code. counts.txt has the differences that are known; none may be added.
T=$PWD O=${1:?a folder for the objects}; H=$T/tests/debug; mkdir -p "$O"/stock "$O"/ours "$O"/plain || exit 2
SDK=$(xcrun --sdk macosx --show-sdk-path); v=$(sed -n 's/^#define SDK_IMG_VERSION \([0-9]*\)u.*/\1/p' "$T"/sdk/sdk_image_format.h)
IMAGE=${SDK_IMAGE:-${RAPID_SDK_IMAGE:-$HOME/.cache/rapid/sdk-macos-format$v.img}}; TABLE=${SDK_TABLE:-$T/sdk/ios_sim_swift_sdk_full.bin}; r=0
clang -std=c11 -O2 "$T"/tests/debug_diff.c -o "$O"/debug_diff || exit 2
cd "$O" || exit 2; pairs=()
for f in "$H"/*.swift; do n=$(basename "$f" .swift); all+=("$n"); done
if [ ! -f stock/done ] || [ -n "$(find "$H" -name '*.swift' -newer stock/done)" ]; then
  for n in "${all[@]}"; do xcrun swiftc -c -g -Onone -enable-testing -parse-as-library -swift-version 6 -target arm64-apple-macos15.0 -sdk "$SDK" -module-name Dbg "$H/$n.swift" -o "stock/$n.o" || exit 2; done
  touch stock/done
fi
for n in "${all[@]}"; do for k in ours plain; do
  [ $k = ours ] && g=-g || g=; rm -f $k/$n.o; printf '%s\t%s\n' "$H/$n.swift" "$O/$k/$n.o" > spec
  "${RAPIDC:-$T/compiler/rapidc_v6}" --target macos --minos 15.0 --sdk 27.0 --sdk-table "$TABLE" --sdk-image "$IMAGE" -swift-version 6 -sdk "$SDK" --one=only --one-open=all \
    --batch spec --module-name Dbg -enable-testing -parse-as-library $g > $k/$n.log 2>&1; done
  [ -f ours/$n.o ] || { echo "$n: refused"; head -3 ours/$n.log | cut -c1-300; r=1; continue; }
  cmp -s <(otool -t ours/$n.o | tail -n +2) <(otool -t plain/$n.o | tail -n +2) || { echo "$n: -g changes the code"; r=1; }
  dwarfdump --verify ours/$n.o > ours/$n.verify 2>&1 || { echo "$n: dwarfdump finds faults"; grep -m3 error ours/$n.verify; r=1; }
  pairs+=("stock/$n.o" "ours/$n.o"); done
./debug_diff --known "$H"/counts.txt "${pairs[@]}" || r=1
exit $r
