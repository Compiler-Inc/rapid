# raw form of the library modules: libs.sh <out dir> <module>...
SDK=$(xcrun --sdk iphonesimulator --show-sdk-path); export SDK; OUT=$1; export OUT; shift; mkdir -p "$OUT"
lib() {
  I=$(ls "$SDK"/usr/lib/swift/"$1".swiftmodule/arm64-apple-ios-simulator.swiftinterface "$SDK"/System/Library/*Frameworks/"$1".framework/Modules/"$1".swiftmodule/arm64-apple-ios-simulator.swiftinterface 2>/dev/null | head -1)
  [ -n "$I" ] || { echo "$1: no interface"; return; }
  FL="$(sed -n 's,^// swift-module-flags: ,,p' "$I") $(sed -n 's,^// swift-module-flags-ignorable: ,,p' "$I" | sed 's/-interface-compiler-version [0-9.]*//')"
  xcrun swift-frontend -emit-silgen $FL -disable-objc-attr-requires-foundation-module -sdk "$SDK" -F "$SDK/System/Library/SubFrameworks" "$I" -o "$OUT/$1.silgen" > "$OUT/$1.err" 2>&1 || echo "$1: $(grep -m1 error: "$OUT/$1.err" | cut -c1-200)"
}
export -f lib
printf '%s\n' "$@" | xargs -P 6 -I{} bash -c 'lib {}'
