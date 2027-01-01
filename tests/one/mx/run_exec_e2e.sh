#!/usr/bin/env bash
# End-to-end check for external macro plugins via -load-plugin-executable and -external-plugin-path:
# freestanding + attached roles, matching reference compiler output under -Onone, -O, and -Osize
# with MallocScribble=1, plus loud diagnostics naming the plugin and module on missing/crashing plugins.
set -euo pipefail

if [ $# -lt 1 ]; then
    echo "usage: $0 <rapid-binary> [sdk-image]" >&2
    exit 2
fi

here=$(cd "$(dirname "$0")" && pwd)
compiler=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
image=${2:-"$HOME/.cache/rapid/sdk-macos-format6.img"}
if [ ! -f "$image" ]; then
    echo "missing SDK image: $image" >&2
    exit 2
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

tools=$(dirname "$(dirname "$(xcrun -f swiftc)")")
sdk=$(xcrun --sdk macosx --show-sdk-path)
target=arm64-apple-macosx15.0
host=$tools/lib/swift/host
server=$tools/bin/swift-plugin-server

mkdir -p "$work/lib"
xcrun swiftc -emit-library -o "$work/lib/libDemo.dylib" -module-name Demo -parse-as-library \
    -sdk "$sdk" -target "$target" -I "$host" -L "$host" \
    -lSwiftSyntax -lSwiftSyntaxMacros -lSwiftSyntaxBuilder -lSwiftDiagnostics \
    -Xlinker -rpath -Xlinker "$host" "$here/Demo.swift"

cc -std=c11 -target "$target" -isysroot "$sdk" -c -o "$work/relay.o" "$here/relay.c"
xcrun swiftc -o "$work/DemoPlugin" -module-name Demo -parse-as-library \
    -sdk "$sdk" -target "$target" -I "$host" -L "$host" \
    -lSwiftSyntax -lSwiftSyntaxMacros -lSwiftSyntaxBuilder -lSwiftDiagnostics \
    -lSwiftParser -lSwiftSyntaxMacroExpansion -Xlinker -rpath -Xlinker "$host" \
    "$here/Demo.swift" "$here/Plugin.swift" "$work/relay.o"

cat > "$work/app.swift" <<'SWIFT'
@freestanding(expression) macro stringify<T>(_ value: T) -> (T, String) = #externalMacro(module: "Demo", type: "Str")
@freestanding(declaration, names: named(madeFunc), named(Made)) macro makeDecl(_ name: String) = #externalMacro(module: "Demo", type: "Fn")
@attached(member, names: named(made), named(init(z:)), named(Keys)) macro Mem() = #externalMacro(module: "Demo", type: "Mem")
@attached(peer, names: suffixed(Twice), arbitrary) macro Peer() = #externalMacro(module: "Demo", type: "Peer")
@attached(extension, conformances: Tagged, names: named(tag)) macro Ext() = #externalMacro(module: "Demo", type: "Ext")
@attached(body) macro Bod() = #externalMacro(module: "Demo", type: "Bod")

protocol Tagged {
    static var tag: String { get }
}

struct Holder {
    #makeDecl("madeFunc")
    @Peer func greet() -> Int { 21 }
}

@Mem @Ext struct Box {
    var a: Int = 1
}

@Bod func computed() -> Int { 99 }

let pair = #stringify(10 + 32)
let b = Box(z: 7)
let h = Holder()
print(pair.0, pair.1, b.a, b.made, Box.tag, h.greetTwice(), Holder.madeFunc(), computed())
SWIFT

xcrun swiftc -target "$target" -sdk "$sdk" -load-plugin-executable "$work/DemoPlugin#Demo" \
    "$work/app.swift" -o "$work/ref"
"$work/ref" > "$work/ref.txt"

for opt in -Onone -O -Osize; do
    MallocScribble=1 "$compiler" -c "$opt" -target "$target" -sdk "$sdk" --sdk-image "$image" \
        -module-name MacroE2E -load-plugin-executable "$work/DemoPlugin#Demo" \
        "$work/app.swift" -o "$work/exec_${opt}.o" > "$work/exec_${opt}.log" 2>&1
    xcrun swiftc -target "$target" "$work/exec_${opt}.o" -o "$work/exec_${opt}"
    MallocScribble=1 "$work/exec_${opt}" > "$work/exec_${opt}.txt"
    diff -u "$work/ref.txt" "$work/exec_${opt}.txt"
    echo "PASS -load-plugin-executable $opt"
done

"$compiler" -c -O -target "$target" -sdk "$sdk" --sdk-image "$image" \
    -module-name MacroE2E -external-plugin-path "$work/lib#$server" \
    "$work/app.swift" -o "$work/ext.o" > "$work/ext.log" 2>&1
xcrun swiftc -target "$target" "$work/ext.o" -o "$work/ext"
MallocScribble=1 "$work/ext" > "$work/ext.txt"
diff -u "$work/ref.txt" "$work/ext.txt"
echo "PASS -external-plugin-path -O"

# Missing plugin must fail loudly naming both executable path and module, without sandbox execvp spam.
missing="$work/DoesNotExist"
if "$compiler" -c -target "$target" -sdk "$sdk" --sdk-image "$image" \
    -module-name MacroE2E -load-plugin-executable "$missing#Demo" \
    "$work/app.swift" -o "$work/missing.o" > "$work/missing.log" 2>&1; then
    echo "FAIL: missing plugin succeeded" >&2
    exit 1
fi
grep -q "$missing" "$work/missing.log"
grep -q "Demo" "$work/missing.log"
if grep -q "sandbox-exec: execvp" "$work/missing.log"; then
    echo "FAIL: unexpected sandbox-exec execvp stderr noise" >&2
    cat "$work/missing.log" >&2
    exit 1
fi
echo "PASS missing plugin diagnostic"

# Crashing plugin must fail loudly naming both executable path and module.
cat > "$work/crash.c" <<'CEOF'
#include <stdlib.h>
int main(void) { abort(); }
CEOF
cc -o "$work/CrashPlugin" "$work/crash.c"
if "$compiler" -c -target "$target" -sdk "$sdk" --sdk-image "$image" \
    -module-name MacroE2E -load-plugin-executable "$work/CrashPlugin#Demo" \
    "$work/app.swift" -o "$work/crash.o" > "$work/crash.log" 2>&1; then
    echo "FAIL: crashing plugin succeeded" >&2
    exit 1
fi
grep -q "$work/CrashPlugin" "$work/crash.log"
grep -q "Demo" "$work/crash.log"
echo "PASS crashing plugin diagnostic"
echo "mx_exec_e2e: ok"
