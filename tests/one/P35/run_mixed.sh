#!/bin/bash
# run_mixed.sh <tree> <SDK image of iOS> <SDK image of macOS> [names]: programs of several files, built by the stock compiler and by the new path.
# Our objects take the place of the stock ones: all, every second one, and the others. The output has to stay the same.
# Only if it does not, each file is tried by itself, to name the wrong one.
# mixed/<name>/platform: "macos" or "ios". Without it our objects are made for the simulator, and for_mac then marks them as
# built for macOS, so that no device is needed. $SIMULATOR is the command that runs a program in the simulator, such as
# "xcrun simctl spawn <device>"; without it the programs for iOS are compiled, and nothing is run.
# mixed/<name>/Kit/: the files of another module, Kit, that the program imports. Its objects are mixed like the others, as Kit-<file>.o.
# mixed/<name>/stock.txt: files that the new path still refuses. The test fails if other files are refused, or fewer.
# Each run works in a new folder in $OUT, whose name is printed first. $JOBS programs are tried at the same time.
tree=$1; ios=$2; macos=$3; shift 3
cd "$(dirname "$0")" || exit 1
here=$PWD; mkdir -p "${OUT:-/tmp/p35}"
out=$(mktemp -d "${OUT:-/tmp/p35}/mixed.XXXXXX") || exit 1
echo "in $out"
# A wrong actor is reported as a warning with file and line, and the program goes on.
export SWIFT_UNEXPECTED_EXECUTOR_LOG_LEVEL=1 SWIFT_IS_CURRENT_EXECUTOR_LEGACY_MODE_OVERRIDE=legacy
clang -std=c11 -Wall -Wextra -Werror -Wpedantic tools/for_mac.c -o "$out/for_mac" || exit 1
mac_sdk=$(xcrun --sdk macosx --show-sdk-path) ios_sdk=$(xcrun --sdk iphonesimulator --show-sdk-path)
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }
link_and_run() {  # <objects> <output>
    xcrun swiftc "${target[@]}" "$1"/*.o -o "$1/program" 2> "$1/link.txt" || { head -${LINES_MAX:-6} "$1/link.txt"; return 1; }
    within $limit $run "$1/program" > "$2" 2>&1; echo "exit $?" >> "$2"
}
# Our objects given behind the name replace the stock ones; whether the program still says the same.
same_with() {  # <name of the mix> <object>...
    local mix=$dir/mix-$1; shift; mkdir "$mix"; cp "$dir"/stock/*.o "$mix/"; cp "$@" "$mix/"
    link_and_run "$mix" "$mix/got" > "$mix/say" && cmp -s "$dir/want" "$mix/got" && return
    { cat "$mix/say"; diff "$dir/want" "$mix/got" 2> /dev/null; } | head -${LINES_MAX:-6}; return 1
}
one_program() {  # <name> <"" or -enable-testing>
    local n=$1 testing=$2 say="$1${2:+ $2}" kind= run= limit=20 bad=0 sdk=$mac_sdk dir="$out/$1$2" target ours
    kind=$(cat "mixed/$n/platform" 2> /dev/null); mkdir -p "$dir/stock" "$dir/ours"
    target=(-target arm64-apple-macosx15.0 -sdk "$mac_sdk"); ours=(--target ios-simulator --minos 18.0 --sdk 27.3 --sdk-image "$ios")
    [ "$kind" = ios ] && { target=(-target arm64-apple-ios18.0-simulator -sdk "$ios_sdk"); run=$SIMULATOR; limit=60; }
    [ "$kind" = macos ] && ours=(--target macos --minos 15.0 --sdk 27.3 -sdk "$mac_sdk" --sdk-image "$macos")
    ours+=($testing -swift-version 6 --sdk-table "$tree/sdk/ios_sim_swift_sdk_full.bin" --one=only --one-open=all)
    local kit=()
    if [ -d "mixed/$n/Kit" ]; then
        for f in "$here/mixed/$n/Kit"/*.swift; do printf '%s\t%s\n' "$f" "$dir/ours/Kit-$(basename "$f" .swift).o"; done > "$dir/kit"
        within 120 "$tree/compiler/rapidc_v6" --batch "$dir/kit" "${ours[@]}" --module-name Kit -parse-as-library \
            --emit-module-image "$dir/Kit.rmi" --one-report="$dir/kit-report" > "$dir/kit.txt" 2>&1
        kit=(--module-image "$dir/Kit.rmi")
    fi
    for f in "$here/mixed/$n"/*.swift; do printf '%s\t%s\n' "$f" "$dir/ours/$(basename "$f" .swift).o"; done > "$dir/files"
    within 120 "$tree/compiler/rapidc_v6" --batch "$dir/files" "${ours[@]}" "${kit[@]}" --module-name M \
        --one-report="$dir/report" > "$dir/ours.txt" 2>&1
    cut -f2 "$dir/kit" "$dir/files" 2> /dev/null | while read -r o; do [ -s "$o" ] || basename "$o" .o | sed 's/$/.swift/'; done | sort > "$dir/refused"
    if [ -z "$testing" ] && ! diff <(sort "mixed/$n/stock.txt" 2> /dev/null) "$dir/refused" > "$dir/list"; then
        echo "$say: other files are refused than stock.txt says"; sed 's/^</  now native:/; s/^>/  now refused:/' "$dir/list" | grep now; bad=1
    fi
    (cd "$dir/stock" && if [ ${#kit[@]} -gt 0 ]; then
        xcrun swiftc -swift-version 6 -module-name Kit $testing "${target[@]}" -parse-as-library -emit-module -c "$here/mixed/$n/Kit"/*.swift &&
        for o in *.o; do mv "$o" "Kit-$o"; done; fi &&
     xcrun swiftc -swift-version 6 -module-name M $testing "${target[@]}" -I . -c "$here/mixed/$n"/*.swift) 2> "$dir/stock.txt" ||
        { echo "$say: stock compiler: $(grep -m3 error: "$dir/stock.txt")"; return 1; }
    [ "$kind" != ios ] || [ -n "$SIMULATOR" ] || { echo "$say: not run, no simulator"; return $bad; }
    link_and_run "$dir/stock" "$dir/want" || { echo "$say: the stock objects do not link"; return 1; }
    local objects=() first=() second=() wrong= o
    for o in "$dir"/ours/*.o; do
        [ -s "$o" ] || continue
        [ -n "$kind" ] || { "$out/for_mac" "$o" "$o.mac" && mv "$o.mac" "$o" || bad=1; }
        objects+=("$o"); if [ $((${#objects[@]} % 2)) = 1 ]; then first+=("$o"); else second+=("$o"); fi
    done
    [ ${#objects[@]} -gt 0 ] || { echo "$say: no file is ours"; return 1; }
    same_with all "${objects[@]}" || wrong=" all"
    [ ${#second[@]} = 0 ] || { same_with first "${first[@]}" || wrong="$wrong first"; same_with second "${second[@]}" || wrong="$wrong second"; } > "$dir/halves"
    if [ -n "$wrong" ]; then
        for o in "${objects[@]}"; do same_with "$(basename "$o" .o)" "$o" || wrong="$wrong $(basename "$o" .o)"; done
        echo "$say: other output with:$wrong"; return 1
    fi
    echo "$say: same output, ${#objects[@]} of $(cat "$dir/kit" "$dir/files" 2> /dev/null | wc -l | tr -d ' ') files ours"; return $bad
}
[ $# -gt 0 ] || set -- $(ls mixed)
for n in "$@"; do for testing in "" -enable-testing; do
    while [ "$(jobs -r | wc -l)" -ge "${JOBS:-4}" ]; do sleep 0.1; done
    { one_program "$n" "$testing" > "$out/$n$testing.txt" 2>&1; echo $? > "$out/$n$testing.code"; } &
done; done
wait
bad=0
for n in "$@"; do for testing in "" -enable-testing; do
    cat "$out/$n$testing.txt"; [ "$(cat "$out/$n$testing.code")" = 0 ] || bad=1
done; done
exit $bad
