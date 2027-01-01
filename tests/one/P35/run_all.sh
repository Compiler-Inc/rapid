#!/bin/bash
# run_all.sh [names]: run_mixed.sh in the tree it stands in, with the images of its format from $IMAGES, and why files are refused.
cd "$(dirname "$0")/../../.." || exit 1
format=$(sed -n 's/^#define SDK_IMG_VERSION \([0-9]*\)u.*/\1/p' sdk/sdk_image_format.h) images=${IMAGES:-${RAPID_SDK_IMAGES_DIR:-$HOME/.cache/rapid}}
export OUT=$PWD/build/mixed; rm -rf "$OUT"
bash tests/one/P35/run_mixed.sh "$PWD" "$images/sdk-ios-format$format.img" "$images/sdk-macos-format$format.img" "$@" | cut -c1-250; code=${PIPESTATUS[0]}
for report in "$OUT"/mixed.*/*/report "$OUT"/mixed.*/*/kit-report; do
    [ -f "$report" ] || continue
    program=$(basename "$(dirname "$report")"); case $program in *-enable-testing) continue;; esac
    files=$(dirname "$report")/files; case $report in *kit-report) files=$(dirname "$report")/kit;; esac
    awk -F'\t' -v p="$program" -v stock="tests/one/P35/mixed/$program/stock.txt" '
        BEGIN {while ((getline x < stock) > 0) known[x] = 1}
        FNR == NR {k = split($1, part, "/"); file[FNR - 1] = part[k]; next}
        $1 != "-" && $2 != "file" && !known[file[$1]] && n[$1]++ < 6 {print "   " p "/" file[$1] ":" $5 " " $2 ": " $8}' "$files" "$report" | cut -c1-260
done
exit $code
