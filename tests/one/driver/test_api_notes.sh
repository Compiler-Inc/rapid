#!/bin/bash
# Pass the compiler and an iOS device image. The SDK carries the API notes.
set -euo pipefail
rapid=$1 image=$2
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
unset TABLE SDK_TABLE
sdk=$(xcrun --sdk iphoneos --show-sdk-path)
cat > "$tmp/Probe.swift" <<'END'
import UIKit
import QuartzCore
public func configure(_ layer: CALayer, _ field: UITextField) {
#if swift(<4.2)
    let alignment: String = kCAGravityCenter
    let key: NSAttributedStringKey = .underlineStyle
    field.defaultTextAttributes = [key.rawValue: NSUnderlineStyle.styleDouble.rawValue]
#else
    let alignment: CALayerContentsGravity = .center
    let key: NSAttributedString.Key = .underlineStyle
    field.defaultTextAttributes = [key: NSUnderlineStyle.double.rawValue]
#endif
    layer.contentsGravity = alignment
}
END
compile() {
    "$rapid" compile --target ios --minos 15.0 -sdk "$sdk" --sdk-image "$image" \
        -O -parse-as-library -swift-version "$1" -c "$tmp/Probe.swift" -o "$tmp/$1.o"
}
for mode in 4 4.2 5 6; do
    compile "$mode"
    test -s "$tmp/$mode.o"
done
# A key in an unrelated dictionary still has its wrapper type.
cat > "$tmp/Probe.swift" <<'END'
import UIKit
func invalid(_ key: NSAttributedStringKey) -> [String: Int] {
    return [key: 1]
}
END
if compile 4 > "$tmp/log" 2>&1; then exit 1; fi
grep -q 'cannot convert dictionary key' "$tmp/log"
