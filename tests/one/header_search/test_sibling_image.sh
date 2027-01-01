#!/usr/bin/env bash
# Usage: test_sibling_image.sh <compiler> <SDK image>
set -eu
compiler=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
image=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
flags=(compile --target macos --minos 13.0 --sdk-image "$image" -c -O -swift-version 6)
cat > Token.swift <<'SRC'
public struct Token {
    public init() {}
}
SRC
"$compiler" "${flags[@]}" -module-name Pieces -parse-as-library --emit-module-image "$work/Pieces.rmi" Token.swift -o Token.o
mkdir -p Pieces.framework/{Headers,Modules}
mkdir -p Values
echo "module Values { header \"Values.h\" export * }" > Values/module.modulemap
echo "enum { itemCount = 7 };" > Values/Values.h
echo 'framework module Pieces { umbrella header "Pieces.h" export * }' > Pieces.framework/Modules/module.modulemap
echo 'typedef int Tag;' > Pieces.framework/Headers/Pieces.h
cat > Base.swift <<'SRC'
import Pieces
import Values
protocol Supply { associatedtype Content }
struct Batch: Supply { typealias Content = [Token] }
class Container<S: Supply> where S.Content == [Token] {
    init(_ value: S) {}
    var size: Int { Int(itemCount) }
}
SRC
cat > main.swift <<'SRC'
final class Local: Container<Batch> {
    init() { super.init(Batch()) }
}
print(Local().size)
SRC
printf '%s\t%s\n' "$work/Base.swift" "$work/Base.o" "$work/main.swift" "$work/main.o" > inputs
"$compiler" "${flags[@]}" -module-name Example -F "$work" -I "$work/Values" --module-image "$work/Pieces.rmi" --batch inputs -whole-module-optimization
test -s Base.o && test -s main.o
sdk=$(xcrun --sdk macosx --show-sdk-path)
"$compiler" link -arch arm64 -platform_version macos 13.0 "$(xcrun --sdk macosx --show-sdk-version)" \
    -syslibroot "$sdk" -L"$sdk/usr/lib/swift" -L"$sdk/usr/lib" -lSystem -lswiftCore -lobjc \
    Token.o Base.o main.o -o example
test "$(./example)" = 7
