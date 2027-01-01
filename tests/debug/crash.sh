#!/bin/bash
# crash.sh <folder>   in a source tree that is built: a program that crashes in ten ways, made with -g by the stock compiler
# and by ours. The stock tool atos names the frames of each crash; both have to give the same functions and lines. Frames
# of ours that nobody wrote (a thunk that the stock compiler leaves by a jump) are counted, not compared.
T=$PWD O=${1:?a folder}; H=$T/tests/debug; mkdir -p "$O" && cd "$O" || exit 2
SDK=$(xcrun --sdk macosx --show-sdk-path); v=$(sed -n 's/^#define SDK_IMG_VERSION \([0-9]*\)u.*/\1/p' "$T"/sdk/sdk_image_format.h)
IMAGE=${SDK_IMAGE:-${RAPID_SDK_IMAGE:-$HOME/.cache/rapid/sdk-macos-format$v.img}}; TABLE=${SDK_TABLE:-$T/sdk/ios_sim_swift_sdk_full.bin}
S="$H/crash/main.swift"; r=0
clang -std=c11 -O1 -mmacosx-version-min=15.0 -c "$H/crash_frames.c" -o frames.o || exit 2
[ stock.o -nt "$S" ] || xcrun swiftc -c -g -Onone -swift-version 6 -target arm64-apple-macos15.0 -sdk "$SDK" -module-name Dbg "$S" -o stock.o || exit 2
printf '%s\t%s\n' "$S" "$O/ours.o" > spec; rm -f ours.o
"${RAPIDC:-$T/compiler/rapidc_v6}" --target macos --minos 15.0 --sdk 27.0 --sdk-table "$TABLE" --sdk-image "$IMAGE" -swift-version 6 -sdk "$SDK" --one=only --one-open=all \
  --batch spec --module-name Dbg -g > ours.log 2>&1
[ -f ours.o ] || { head -5 ours.log | cut -c1-300; exit 1; }
for k in stock ours; do xcrun swiftc -target arm64-apple-macos15.0 -sdk "$SDK" $k.o frames.o -o $k || exit 2; done
for i in 1 2 3 4 5 6 7 8 9 10; do
  for k in stock ours; do
    ./$k $i > $k.$i.out 2>&1; echo "exit $?" > $k.$i.txt
    a=($(sed -n "s/^FRAME //p" $k.$i.out)); [ ${#a[@]} -gt 0 ] || { echo "CRASH $i: no frames of $k"; tail -1 $k.$i.out; r=1; continue; }
    atos -o $k -l 0x100000000 "${a[@]}" | sed 's/ (in [a-z]*)//' >> $k.$i.txt; done
  for k in stock ours; do grep -v "compiler-generated" $k.$i.txt > $k.$i.own; done
  if diff stock.$i.own ours.$i.own > diff.$i; then echo "CRASH $i same frames=$(($(wc -l < stock.$i.own) - 1)) generated: stock=$(grep -c compiler-generated stock.$i.txt) ours=$(grep -c compiler-generated ours.$i.txt)"
  else echo "CRASH $i differs"; cat diff.$i; r=1; fi; done
exit $r
