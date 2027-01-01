#!/bin/bash
# stock.sh <folder of probes>: writes <probe>.functions, the functions that the stock object of a probe defines, sorted;
# and stubs.stops.
# Runs on a build machine. test_whole.c compares its own list with these.
cd "$1" || exit 1
work=$(mktemp -d) || exit 1
trap 'rm -r "$work"' EXIT
sdk=$(xcrun --sdk iphonesimulator --show-sdk-path)
for probe in *.swift; do
    name=${probe%.swift}
    library=-parse-as-library
    case $name in *script) library= ;; esac
    mode=6
    case $name in *globals) mode=5 ;; esac
    for form in sil c; do
        what=-emit-sil
        [ $form = c ] && what=-c
        xcrun --sdk iphonesimulator swiftc -frontend $what -Onone $library -module-name M -swift-version $mode \
            -sdk "$sdk" -target arm64-apple-ios26.0-simulator -primary-file "$probe" -o "$work/$form" || exit 1
    done
    # a definition starts with `sil` and ends with `{`; some of them are dropped before the object is written.
    # Copies of library functions, witnesses, derived members and the executor of an actor are made by others.
    sed -nE '/^sil .*\{$/s/^sil ([^@]*(@[^ ]*"[^@]*)?)?@([^ ]+) : .*$/\3/p' "$work/sil" |
        grep -E '^(main|async_Main|\$s1M.*)$' | grep -vE 'TW$|__derived|4hash4into|9hashValue|15unownedExecutor' | LC_ALL=C sort > "$work/made"
    xcrun nm -U "$work/c" | sed -nE 's/^[0-9a-f]+ [Tt] _(.*)$/\1/p' | LC_ALL=C sort > "$work/kept"
    LC_ALL=C comm -12 "$work/made" "$work/kept" > "$name.functions"
    # what the inits that stop the program are given, and whether they go to an executor; test_whole.c, compare_stops
    if [ "$name" = stubs ]; then
        xcrun --sdk iphonesimulator swiftc -frontend -emit-silgen -Onone $library -module-name M -swift-version $mode \
            -sdk "$sdk" -target arm64-apple-ios26.0-simulator -primary-file "$probe" -o "$work/raw" || exit 1
        awk '/^sil / { line = $0; sub(/.*\[ossa\] @/, "", line); sub(/ .*/, "", line) }
             /string_literal utf8 / { split($0, part, "\""); line = line " \"" part[2] "\"" }
             /\$Builtin.IntLiteral, / { sub(/.*IntLiteral, /, ""); line = line " " ($0 + 0) }
             /hop_to_executor/ { line = line " hop" }
             / = function_ref .*25_unimplementedInitializer/ { print line }' "$work/raw" | LC_ALL=C sort > stubs.stops
    fi
    echo "$name: $(wc -l < "$work/made") made, $(wc -l < "$name.functions") kept"
done
