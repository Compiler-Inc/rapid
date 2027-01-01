#!/bin/bash
# Pass a compiler with both tvOS images installed in its usual cache.
set -euo pipefail
rapid=$1
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
unset TABLE SDK_TABLE

cat >"$tmp/Flags.h" <<'END'
#if TARGET_OS_TV && !TARGET_OS_IOS && TARGET_OS_SIMULATOR == SIM && __ENVIRONMENT_TV_OS_VERSION_MIN_REQUIRED__ == 150000
typedef int Count;
#endif
END
echo 'module Flags { header "Flags.h" export * }' >"$tmp/module.modulemap"
cat >"$tmp/Probe.swift" <<'END'
#if !os(tvOS) || os(iOS) || os(macOS)
#error("wrong system")
#endif
#if (SIM && !targetEnvironment(simulator)) || (!SIM && targetEnvironment(simulator))
#error("wrong environment")
#endif
@available(iOS, unavailable)
@available(tvOS 15.0, *)
public func readValue() -> Count { 3 }

public func check() -> Int32 {
    if #available(iOS 99, tvOS 15, *) { return readValue() }
    return -1
}
public func later() -> Bool {
    if #available(tvOS 16.0, *) { return true }
    return false
}
END
cat >"$tmp/Unavailable.swift" <<'END'
@available(tvOS, unavailable)
public func disabled() -> Int { 0 }
public func callDisabled() -> Int { disabled() }
END

for platform in tvos tvos-simulator; do
    config=$("$rapid" sdk init --platform "$platform" --dry-run)
    sdk=$(sed -n 's/^sdk=//p' <<<"$config")
    target=$(sed -n 's/^target=//p' <<<"$config")
    image=$(sed -n 's/^sdk_image=//p' <<<"$config")
    test -s "$image"
    if [[ $platform == tvos ]]; then
        id=3 sim=0 flag=DEVICE
    else
        id=8 sim=1 flag=SIM
    fi
    "$rapid" compile -print-target-info -target "$target" >"$tmp/info"
    grep -q -- "-$platform\"" "$tmp/info"
    if "$rapid" compile -target "$target" -sdk "$sdk" --sdk-image "$image" -c -parse-as-library \
        "$tmp/Unavailable.swift" -o "$tmp/refused.o" >"$tmp/diagnostics" 2>&1; then exit 1; fi
    grep -q 'availability_decl_unavailable' "$tmp/diagnostics"
    test ! -e "$tmp/refused.o"
    "$rapid" compile --target "$platform" --minos 15.0 -sdk "$sdk" -O -parse-as-library -module-name Flags \
        -D "$flag" -Xcc "-DSIM=$sim" -Xcc "-fmodule-map-file=$tmp/module.modulemap" -import-underlying-module \
        -c "$tmp/Probe.swift" -o "$tmp/probe.o"
    flags=$(otool -s __DATA __objc_imageinfo "$tmp/probe.o" | awk 'END {print $3}')
    test "$(( (16#$flags >> 5) & 1 ))" = "$sim"
    version=$(otool -l "$tmp/probe.o" | awk '$1 == "sdk" {print $2}')
    "$rapid" link -arch arm64 -dylib -platform_version "$platform" 15.0 "$version" -syslibroot "$sdk" \
        -L"$sdk/usr/lib/swift" -L"$sdk/usr/lib" -lSystem -lobjc -lswiftCore "$tmp/probe.o" -o "$tmp/probe.dylib"
    for file in "$tmp/probe.o" "$tmp/probe.dylib"; do
        otool -l "$file" | awk -v id="$id" '$1 == "platform" { p = $2 } $1 == "minos" { m = $2 } END { exit p != id || m != 15 }'
    done
done
