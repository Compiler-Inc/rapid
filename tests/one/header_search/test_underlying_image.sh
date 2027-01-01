#!/bin/bash
# Pass a compiler and macOS SDK image. A client needs both halves of a framework.
set -euo pipefail
compiler=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
image=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
unset TABLE SDK_TABLE
sdk=$(xcrun --sdk macosx --show-sdk-path)
flags=(compile --target macos --minos 13.0 -sdk "$sdk" --sdk-image "$image" -F "$work" -O -c)
mkdir -p Units.framework/{Headers,Modules}
echo 'framework module Units { umbrella header "Units.h" export * }' > Units.framework/Modules/module.modulemap
cat > Units.framework/Headers/Units.h <<'END'
#import <Foundation/Foundation.h>
typedef int Quantity;
enum { defaultQuantity = 11 };
END
cat > Measure.swift <<'END'
public struct Measure {
    public let amount: Quantity
    public init(_ n: Quantity) { amount = n }
}
END
"$compiler" "${flags[@]}" -module-name Units -parse-as-library -import-underlying-module \
    --emit-module-image Units.rmi Measure.swift -o Measure.o
cat > main.swift <<'END'
import Units
let q: Quantity = Quantity(defaultQuantity)
let span = NSRange(location: 3, length: Int(Measure(q).amount))
print(span.location, span.length)
END
"$compiler" "${flags[@]}" --module-image Units.rmi -module-name Reader main.swift -o main.o
"$compiler" link -arch arm64 -platform_version macos 13.0 "$(xcrun --sdk macosx --show-sdk-version)" \
    -syslibroot "$sdk" -L"$sdk/usr/lib/swift" -L"$sdk/usr/lib" -F"$sdk/System/Library/Frameworks" \
    -lSystem -lswiftCore -lobjc -framework Foundation Measure.o main.o -o reader
test "$(./reader)" = "3 11"

# A plain import in a dependency does not make the underlying module visible.
echo 'import Units' > Middle.swift
"$compiler" "${flags[@]}" -module-name Middle -parse-as-library --module-image Units.rmi \
    --emit-module-image Middle.rmi Middle.swift -o Middle.o
cat > Probe.swift <<'END'
import Middle
public func number() -> Quantity { 3 }
END
client() {
    "$compiler" "${flags[@]}" -parse-as-library --module-image Units.rmi --module-image Middle.rmi \
        -module-name Consumer Probe.swift -o Probe.o
}
if client > log 2>&1; then exit 1; fi
grep -q "cannot find type 'Quantity'" log
echo '@_exported import Units' > Middle.swift
"$compiler" "${flags[@]}" -module-name Middle -parse-as-library --module-image Units.rmi \
    --emit-module-image Middle.rmi Middle.swift -o Middle.o
client
