#!/bin/bash
# dump.sh <programs> <dumps> [<part> <parts>]: the stock declaration dumps that test_stock reads. <programs>/<group>/<case>/*.swift
# become <dumps>/<group>/<case>/<File>.swift.json. What is there already is kept.
export PROGRAMS=$1 DUMPS=$2 SDK=$(xcrun --sdk iphonesimulator --show-sdk-path)
one() {
    from=$PROGRAMS/$1 to=$DUMPS/$1
    [ -e "$to/done" ] && return
    mkdir -p "$to"
    args=(); [ -e "$from/main.swift" ] || args+=(-parse-as-library)
    for f in "$from"/*.swift; do args+=(-primary-file "$f"); done
    for f in "$from"/*.swift; do args+=(-o "$to/$(basename "$f").raw"); done
    xcrun swiftc -frontend -sdk "$SDK" -target arm64-apple-ios26.0-simulator -module-name M -swift-version 6 \
        -module-cache-path "$DUMPS/cache" -dump-ast -dump-ast-format json "${args[@]}" 2> "$to/errors"
    for f in "$to"/*.raw; do
        [ -e "$f" ] || continue
        # the names of protocols in requirements are symbols without the prefix that the demangler looks for
        sed 's/"protocol":"s:/"protocol":"$s/g' "$f" | xcrun swift-demangle > "${f%.raw}.json"
        rm "$f"
    done
    touch "$to/done"
}
export -f one
(cd "$PROGRAMS" && ls -d */*/) | sed 's:/$::' | awk -v p="${3:-0}" -v n="${4:-1}" 'NR % n == p' | xargs -P 5 -I{} bash -c 'one {}'
