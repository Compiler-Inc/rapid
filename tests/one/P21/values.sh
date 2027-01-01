#!/bin/sh
# usage: values.sh <one_test> : the object of values.tt, linked with stock code, has to give the values of the stock object.
# Without one_test only the stock object is run, which checks values.swift itself. ONE_LINK is the compiler, ONE_RUN starts it.
cd "$(dirname "$0")" || exit 1
O=$(mktemp -d) || exit 1
trap 'rm -rf "$O"' EXIT
LINK=${ONE_LINK:-xcrun --sdk iphonesimulator swiftc -target arm64-apple-ios26.0-simulator}
RUN=${ONE_RUN-xcrun simctl spawn booted}
$LINK -module-name M -parse-as-library -swift-version 5 -c values_stock.swift -o "$O/stock.o" || exit 1
for f in stock ours; do
    if [ $f = ours ]; then
        [ -n "$1" ] || break
        "$1" ir-to-obj -m M --prelude prelude.swift values.tt -o "$O/ours.o" || exit 1
    fi
    $LINK -module-name Values -swift-version 5 values.swift "$O/$f.o" -o "$O/$f" || exit 1
    echo "$f: $($RUN "$O/$f")"
    $RUN "$O/$f" > /dev/null || exit 1
done
