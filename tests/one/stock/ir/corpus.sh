#!/bin/bash
# corpus.sh TOOL FEATURES OUT: raw stock SIL of every case below FEATURES (tests/features) in OUT/sil, what TOOL (sil_to_ir)
# makes of it in OUT/ir, and the numbers by feature, with all reasons, on standard output. It is quick to make and large
# to keep, so only the numbers are stored, in corpus.txt.
set -u
here=$(cd "$(dirname "$0")" && pwd); tool=$1; features=$2; out=$3; mkdir -p "$out/sil" "$out/ir" || exit 1
sdk=$(xcrun --sdk iphonesimulator --show-sdk-path)
one() {
    name=$(basename "$(dirname "$1")")+$(basename "$1"); [ -s "$3/$name.sil" ] && exit 0
    swiftc -target arm64-apple-ios18.0-simulator -sdk "$2" -swift-version 6 -enable-testing -wmo -module-name M -emit-silgen \
        -Xllvm -sil-print-types -Xllvm -sil-print-no-uses "$1"*.swift -o "$3/$name.sil" 2> /dev/null || echo "stock refuses $name" >&2
}
export -f one
ls -d "$features"/*/*/ | xargs -P 10 -I{} bash -c 'one "$@"' _ {} "$sdk" "$out/sil"
convert() { "$tool" --names "$here/sdk.names" --out-dir "$out/ir" "$@" 2>&1; }
echo "# What tools/sil_to_ir.c makes of the raw SIL of tests/features (iOS simulator SDK, -swift-version 6 -enable-testing -wmo)."
echo "# Made by corpus.sh."
printf '%-28s %9s %9s %9s %7s\n' feature cases functions converted percent
ls "$out/sil" | sed 's/+.*//' | sort -u | while read -r feature; do
    convert "$out/sil/$feature"+*.sil | awk -v x="$feature" '/functions with a body/ { printf "%-28s %9d %9d %9d %7.1f\n", x, $1, $3, $8, $3 ? 100 * $8 / $3 : 100 }'
done
echo
convert "$out"/sil/*.sil | sed "s,$out/sil/,,"
