#!/bin/bash
# stock.sh <file.swift> <out> [flags]: raw SIL of a probe, without comments and debug lines. Runs on a build machine.
# A probe with the line `// script` is a main file: its top-level code runs.
library=-parse-as-library; grep -q '^// script$' "$1" && library=
SDK=$(xcrun --sdk iphonesimulator --show-sdk-path)
xcrun swiftc -frontend -emit-silgen $library -module-name M -swift-version 6 -sdk "$SDK" \
    -target arm64-apple-ios18.4-simulator "${@:3}" "$1" -o "$2.raw" 2> "$2.err" || grep error: "$2.err" | head
grep -vE '^ *(debug_value|//)' "$2.raw" | sed -E 's, *// .*$,,' | cat -s > "$2"
