#!/usr/bin/env bash
# End-to-end test for external Swift macro plugin support in `rapid build --native-only`.
# Builds a 3-target SwiftPM package with zero external dependencies:
#   - MyMacros (.macro): implements plugin protocol v8 directly over stdin/stdout
#   - MyLib (.target): declares #externalMacro for 6 roles (expression, declaration, member, peer, accessor, extension)
#   - App (.executableTarget): uses all 6 macros and prints results
# Verifies:
#   1. Native macOS arm64 build via `rapid build --native-only --triple macos` matches `swiftc` stdout.
#   2. Warm rebuild hits build_cache for both macro plugin and runtime targets.
#   3. Cross-compiling for iOS Simulator builds MyMacros for host macOS arm64 and MyLib+App for iOS Simulator.
set -euo pipefail

RAPID="${1:?usage: $0 <rapid-binary> [macos-sdk-image] [ios-sdk-image]}"
RAPID="$(cd "$(dirname "$RAPID")" && pwd)/$(basename "$RAPID")"
MAC_IMG="${2:-$HOME/.cache/rapid/sdk-macos-format6.img}"
IOS_IMG="${3:-$HOME/.cache/rapid/sdk-ios-format6.img}"

if [ ! -f "$MAC_IMG" ]; then
    echo "missing macOS SDK image: $MAC_IMG" >&2
    exit 2
fi

MAC_SDK="$(xcrun --sdk macosx --show-sdk-path)"
MAC_VER="$(xcrun --sdk macosx --show-sdk-version)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

mkdir -p "$WORK/pkg/Sources/MyMacros" "$WORK/pkg/Sources/MyLib" "$WORK/pkg/Sources/App"

cat > "$WORK/pkg/Package.swift" <<'SWIFT'
// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "MacroDemo",
    platforms: [.iOS(.v17), .macOS(.v15)],
    products: [
        .library(name: "MyLib", targets: ["MyLib"]),
        .executable(name: "App", targets: ["App"]),
    ],
    targets: [
        .macro(name: "MyMacros"),
        .target(name: "MyLib", dependencies: ["MyMacros"]),
        .executableTarget(name: "App", dependencies: ["MyLib"]),
    ]
)
SWIFT

cat > "$WORK/pkg/Sources/MyMacros/main.swift" <<'SWIFT'
import Darwin

func readExact(_ count: Int) -> [UInt8]? {
    if count == 0 { return [] }
    var buf = [UInt8](repeating: 0, count: count)
    var got = 0
    while got < count {
        let n = buf.withUnsafeMutableBytes { raw -> Int in
            guard let base = raw.baseAddress else { return -1 }
            return read(0, base.advanced(by: got), count - got)
        }
        if n <= 0 { return nil }
        got += n
    }
    return buf
}

func writeAll(_ bytes: [UInt8]) -> Bool {
    var sent = 0
    while sent < bytes.count {
        let n = bytes.withUnsafeBytes { raw -> Int in
            guard let base = raw.baseAddress else { return -1 }
            return write(1, base.advanced(by: sent), bytes.count - sent)
        }
        if n <= 0 { return false }
        sent += n
    }
    return true
}

func jsonString(_ s: String) -> String {
    var out = "\""
    for u in s.utf8 {
        switch u {
        case 34: out += "\\\""
        case 92: out += "\\\\"
        case 10: out += "\\n"
        case 13: out += "\\r"
        case 9: out += "\\t"
        default:
            out.append(Character(UnicodeScalar(u)))
        }
    }
    out += "\""
    return out
}

func findSubstring(_ hay: [UInt8], _ needle: [UInt8], from start: Int) -> Int? {
    if needle.isEmpty { return start }
    if start + needle.count > hay.count { return nil }
    var i = start
    while i + needle.count <= hay.count {
        var ok = true
        var j = 0
        while j < needle.count {
            if hay[i + j] != needle[j] { ok = false; break }
            j += 1
        }
        if ok { return i }
        i += 1
    }
    return nil
}

func extractJSONString(_ msg: String, key: String, after marker: String? = nil) -> String? {
    let bytes = Array(msg.utf8)
    var searchStart = 0
    if let m = marker {
        guard let pos = findSubstring(bytes, Array(m.utf8), from: 0) else { return nil }
        searchStart = pos
    }
    let pat = Array("\"\(key)\":\"".utf8)
    guard let kpos = findSubstring(bytes, pat, from: searchStart) else { return nil }
    var i = kpos + pat.count
    var out: [UInt8] = []
    while i < bytes.count {
        let b = bytes[i]
        if b == 92 && i + 1 < bytes.count {
            let next = bytes[i + 1]
            switch next {
            case 110: out.append(10)
            case 114: out.append(13)
            case 116: out.append(9)
            case 34: out.append(34)
            case 92: out.append(92)
            default: out.append(next)
            }
            i += 2
            continue
        }
        if b == 34 { break }
        out.append(b)
        i += 1
    }
    return String(decoding: out, as: UTF8.self)
}

func sendJSON(_ s: String) -> Bool {
    let body = Array(s.utf8)
    let len = UInt64(body.count)
    var hdr = [UInt8](repeating: 0, count: 8)
    for i in 0..<8 {
        hdr[i] = UInt8((len >> (UInt64(i) * 8)) & 0xff)
    }
    return writeAll(hdr) && writeAll(body)
}

while let hdr = readExact(8) {
    var len: UInt64 = 0
    for i in 0..<8 {
        len |= UInt64(hdr[i]) << (UInt64(i) * 8)
    }
    guard let body = readExact(Int(len)) else { break }
    let msg = String(decoding: body, as: UTF8.self)
    if msg.contains("\"getCapability\"") {
        _ = sendJSON("{\"getCapabilityResult\":{\"capability\":{\"protocolVersion\":8,\"features\":[]}}}")
        continue
    }
    let typeName = extractJSONString(msg, key: "typeName") ?? ""
    let expanded: String
    switch typeName {
    case "StringifyMacro":
        let src = extractJSONString(msg, key: "source", after: "\"syntax\"") ?? ""
        var inner = src
        if let lp = inner.firstIndex(of: "("), let rp = inner.lastIndex(of: ")"), lp < rp {
            inner = String(inner[inner.index(after: lp)..<rp])
        }
        expanded = "(\(inner), \(jsonString(inner)))"
    case "MakeDeclMacro":
        expanded = "let madeValue = 42"
    case "AddAnswerMacro":
        expanded = "var answer: Int { 7 }"
    case "AddTwiceMacro":
        expanded = "func greetTwice() -> Int { 21 * 2 }"
    case "ConstGetMacro":
        expanded = "{ get { 99 } }"
    case "AddTagMacro":
        expanded = "extension Item: Tagged { static var tag: String { \"ok\" } }"
    default:
        _ = sendJSON("{\"expandMacroResult\":{\"expandedSource\":null,\"diagnostics\":[{\"severity\":\"error\",\"message\":\"unknown macro type \(typeName)\"}]}}")
        continue
    }
    _ = sendJSON("{\"expandMacroResult\":{\"expandedSource\":\(jsonString(expanded)),\"diagnostics\":[]}}")
}
SWIFT

cat > "$WORK/pkg/Sources/MyLib/Macros.swift" <<'SWIFT'
public protocol Tagged {
    static var tag: String { get }
}

@freestanding(expression)
public macro stringify<T>(_ value: T) -> (T, String) = #externalMacro(module: "MyMacros", type: "StringifyMacro")

@freestanding(declaration, names: named(madeValue))
public macro makeDecl() = #externalMacro(module: "MyMacros", type: "MakeDeclMacro")

@attached(member, names: named(answer))
public macro AddAnswer() = #externalMacro(module: "MyMacros", type: "AddAnswerMacro")

@attached(peer, names: suffixed(Twice))
public macro AddTwice() = #externalMacro(module: "MyMacros", type: "AddTwiceMacro")

@attached(accessor)
public macro ConstGet() = #externalMacro(module: "MyMacros", type: "ConstGetMacro")

@attached(extension, conformances: Tagged, names: named(tag))
public macro AddTag() = #externalMacro(module: "MyMacros", type: "AddTagMacro")
SWIFT

cat > "$WORK/pkg/Sources/App/main.swift" <<'SWIFT'
import MyLib

struct Holder {
    #makeDecl()
    @AddTwice func greet() -> Int { 21 }
    @ConstGet var constVal: Int
}

@AddAnswer @AddTag struct Item {
    var base: Int = 1
}

let pair = #stringify(10 + 32)
let h = Holder()
let item = Item()
print(pair.0, pair.1, h.madeValue, h.greetTwice(), h.constVal, item.answer, Item.tag)
SWIFT

echo "=== 1. Reference build with swiftc ==="
mkdir -p "$WORK/ref"
xcrun swiftc -target arm64-apple-macosx15.0 -sdk "$MAC_SDK" \
    "$WORK/pkg/Sources/MyMacros/main.swift" -o "$WORK/ref/MyMacros"
xcrun swiftc -emit-module -emit-library -module-name MyLib -parse-as-library \
    -target arm64-apple-macosx15.0 -sdk "$MAC_SDK" \
    -load-plugin-executable "$WORK/ref/MyMacros#MyMacros" \
    "$WORK/pkg/Sources/MyLib/Macros.swift" \
    -emit-module-path "$WORK/ref/MyLib.swiftmodule" -o "$WORK/ref/libMyLib.dylib"
xcrun swiftc -target arm64-apple-macosx15.0 -sdk "$MAC_SDK" \
    -I "$WORK/ref" -L "$WORK/ref" -lMyLib -Xlinker -rpath -Xlinker "$WORK/ref" \
    -load-plugin-executable "$WORK/ref/MyMacros#MyMacros" \
    "$WORK/pkg/Sources/App/main.swift" -o "$WORK/ref/App"
"$WORK/ref/App" > "$WORK/ref.txt"
cat "$WORK/ref.txt"

echo "=== 2. Cold rapid build --native-only (macOS) ==="
if ! "$RAPID" build "$WORK/pkg" --output "$WORK/out-mac" --cache "$WORK/cache" \
    --sdk "$MAC_SDK" --sdk-version "$MAC_VER" \
    --sdk-image "$MAC_IMG" --host-sdk-image "$MAC_IMG" \
    --triple macos --minimum-os 15.0 --native-only > "$WORK/cold.log" 2>&1; then
    cat "$WORK/cold.log" >&2
    exit 1
fi
cat "$WORK/cold.log"
grep -q "macros_compiled=1 macros_restored=0" "$WORK/cold.log"
grep -q "compiled=2 restored=0" "$WORK/cold.log"
"$WORK/out-mac/App" > "$WORK/ours.txt"
diff -u "$WORK/ref.txt" "$WORK/ours.txt"
echo "PASS macOS output parity"

echo "=== 3. Warm rapid build --native-only (macOS cache hit) ==="
if ! "$RAPID" build "$WORK/pkg" --output "$WORK/out-mac2" --cache "$WORK/cache" \
    --sdk "$MAC_SDK" --sdk-version "$MAC_VER" \
    --sdk-image "$MAC_IMG" --host-sdk-image "$MAC_IMG" \
    --triple macos --minimum-os 15.0 --native-only > "$WORK/warm.log" 2>&1; then
    cat "$WORK/warm.log" >&2
    exit 1
fi
cat "$WORK/warm.log"
grep -q "macros_compiled=0 macros_restored=1" "$WORK/warm.log"
grep -q "compiled=0 restored=2" "$WORK/warm.log"
"$WORK/out-mac2/App" > "$WORK/ours2.txt"
diff -u "$WORK/ref.txt" "$WORK/ours2.txt"
echo "PASS macOS warm cache hit"

if [ -f "$IOS_IMG" ]; then
    echo "=== 4. Cross-build for iOS Simulator (macro compiled for host macOS arm64) ==="
    IOS_SDK="$(xcrun --sdk iphonesimulator --show-sdk-path)"
    IOS_VER="$(xcrun --sdk iphonesimulator --show-sdk-version)"
    if ! "$RAPID" build "$WORK/pkg" --output "$WORK/out-ios" --cache "$WORK/cache" \
        --identifier org.example.macrodemo \
        --sdk "$IOS_SDK" --sdk-version "$IOS_VER" \
        --sdk-image "$IOS_IMG" --host-sdk-image "$MAC_IMG" \
        --triple ios-simulator --minimum-os 17.0 --native-only > "$WORK/ios.log" 2>&1; then
        cat "$WORK/ios.log" >&2
        exit 1
    fi
    cat "$WORK/ios.log"
    grep -q "macros_compiled=0 macros_restored=1" "$WORK/ios.log"
    grep -q "compiled=2 restored=0" "$WORK/ios.log"
    test -d "$WORK/out-ios/App.app"
    echo "PASS iOS Simulator cross-build reusing cached host macOS macro plugin"
fi

echo "run_package_macro_e2e: ok"
