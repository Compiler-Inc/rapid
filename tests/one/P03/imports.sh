#!/bin/bash
# imports.sh <folder> [sdk] [target]: writes <folder>/imports, lines "name version yes|no", as the stock compiler answers
# `#if canImport(...)`: for every module name of every SDK and of the compiler, for the submodules that the maps of the SDK name,
# and for versions around those of the SDK. A version is `any`, `_version` or, with a `_` before it, `_underlyingVersion`.
# For: test_import <path of the sdk> <target> <folder>/imports
set -u
out=$1; name=${2:-iphonesimulator}; target=${3:-arm64-apple-ios26.0-simulator}
dev=$(xcode-select -p); sdk=$(xcrun --sdk "$name" --show-sdk-path); mkdir -p "$out" || exit 1
{
    find "$dev/Platforms" "$dev/Toolchains" \( -name '*.framework' -o -name '*.swiftmodule' \) -prune -print 2>/dev/null |
        sed -e 's/.*\///' -e 's/\.[a-z]*$//'
    find "$dev/Platforms" "$dev/Toolchains" -name '*.modulemap' -print0 2>/dev/null |
        xargs -0 cat | sed -nE 's/^[a-z ]*module "?([A-Za-z_][A-Za-z_0-9]*).*/\1/p'
    echo NoSuchModule
} | grep -E '^[A-Za-z_][A-Za-z_0-9]*$' | sort -u > "$out/names"
{
    sed 's/$/ any/' "$out/names"
    # Every pair of a top module and a name that stands somewhere in the same map, of which many are no submodules.
    find -H "$sdk/usr/include" "$sdk/System/Library/Frameworks" -name '*.modulemap' | while read -r map; do
        top=$(sed -nE 's/^(framework )?module "?([A-Za-z_][A-Za-z_0-9]*).*/\2/p' "$map" | head -1)
        [ -z "$top" ] || sed -nE 's/^ +(explicit |extern |framework )*module "?([A-Za-z_][A-Za-z_0-9]*).*/'"$top"'.\2 any/p' "$map"
    done | sort -u
    for m in SwiftUI UIKit AppKit CoreData CoreText AdSupport ARKit Foundation Combine Dispatch os _Concurrency SQLite3 IOKit.usb \
             os.log QuartzCore Accelerate Swift CryptoKit WebKit; do
        for v in 0 1 1.0.1 2 6.4 6.5 8.2.11.1 8.2.11.2 1635.3 1635.4 9127.0.85 9128 99999; do echo "$m $v"; echo "$m _$v"; done; done
} > "$out/asked"
while read -r n v; do
    case $v in any) c=$n;; _*) c="$n, _underlyingVersion: ${v#_}";; *) c="$n, _version: $v";; esac
    printf '#if canImport(%s)\n#warning("yes %s %s")\n#endif\n' "$c" "$n" "$v"
done < "$out/asked" > "$out/imports.swift"
xcrun swiftc -frontend -typecheck -sdk "$sdk" -target "$target" -module-name M "$out/imports.swift" 2>&1 |
    sed -nE 's/.*warning: yes ([A-Za-z_0-9.]+ [a-z0-9_.]+).*/\1/p' | sort -u > "$out/yes"
[ -s "$out/yes" ] || exit 1
sort -u "$out/asked" > "$out/all"
{ sed 's/$/ yes/' "$out/yes"; comm -23 "$out/all" "$out/yes" | sed 's/$/ no/'; } | sort > "$out/imports"
