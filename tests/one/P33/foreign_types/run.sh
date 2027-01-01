#!/bin/sh
# run.sh <SDK image> [test_foreign]: compares the records of C types with those of the stock compiler, then runs a
# program of two images, one with the metadata of the stock compiler and one with ours, in both orders.
set -e
image=$1
test=${2:-build/obj/tests/one/P33/test_foreign}
here=$(dirname "$0")
work=$(mktemp -d "${TMPDIR:-/tmp}/foreign.XXXXXX")
trap 'rm -rf "$work"' EXIT
phone="-target arm64-apple-ios27.0-simulator -sdk $(xcrun --sdk iphonesimulator --show-sdk-path)"
mac="-target arm64-apple-macosx26.0 -sdk $(xcrun --sdk macosx --show-sdk-path)"
for f in types more; do
    xcrun swiftc -c -parse-as-library $phone -module-name K -Onone -suppress-warnings -module-cache-path "$work/cache" \
        "$here/$f.swift" -o "$work/$f.o"
done
xcrun swiftc -c -parse-as-library $mac -module-name Two -Onone -suppress-warnings -module-cache-path "$work/cache" \
    "$here/two_images.swift" -o "$work/two.o"
RAPIDC_SDK_IMAGE=$image RAPIDC_FOREIGN_STOCK="$work/types.o:$work/more.o" "$test"
RAPIDC_SDK_IMAGE=$image RAPIDC_FOREIGN_STOCK="$work/two.o" RAPIDC_FOREIGN_OUT="$work/ours" "$test"
xcrun clang -std=c11 -Wall -Wextra -Werror -c -target arm64-apple-macosx26.0 "$here/ours.c" -o "$work/shim.o"
xcrun swiftc $mac -emit-library "$work/shim.o" "$work/ours.0.o" -lswiftCore -lswiftCoreFoundation -lswiftCoreGraphics -framework Foundation -framework CoreGraphics \
    -L "$(xcrun --sdk macosx --show-sdk-path)/usr/lib/swift" \
    -Xlinker -install_name -Xlinker "$work/libours.dylib" -o "$work/libours.dylib"
xcrun swiftc $mac "$work/two.o" "$work/libours.dylib" -o "$work/two"
for first in stock ours; do
    echo "$first first"
    perl -e 'alarm 20; exec @ARGV' "$work/two" $first > "$work/$first.txt" || { cat "$work/$first.txt"; exit 1; }
done
cat "$work/ours.txt"
cmp "$work/stock.txt" "$work/ours.txt"
