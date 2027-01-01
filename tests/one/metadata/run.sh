#!/bin/sh
# run.sh <test_meta> <SDK image> [folder]: our metadata of each kind of type against the stock compiler's.
# On a build machine, from the top of the repository. A kind is right if the runtime gives the same pointer for both.
T=$(cd "$(dirname "$0")" && pwd) TEST=${1:?} IMAGE=${2:?} O=${3:-build/one-metadata}
rm -rf "$O"; mkdir -p "$O" || exit 1
FLAGS="-target arm64-apple-macos26.0 -swift-version 6"
"$TEST" "$IMAGE" "$T/types.swift" "$T/kinds.txt" "$O/ours.o" || exit 1
awk -F' [|]' 'function trim(s) { gsub(/^ +| +$/, "", s); return s }
BEGIN { print "import L\nimport Foundation\nimport CoreGraphics\nnonisolated(unsafe) var wrong = 0, right = 0\nfunc same(_ n: String, _ a: Any.Type, _ b: Any.Type) {\n    if a == b { right += 1; return }\n    wrong += 1\n    print(\"WRONG \\(n): \\(String(reflecting: a)), stock has \\(String(reflecting: b))\")\n}" }
{ n = trim($1); p = trim($2); t = trim($3)
  if (p == "") { printf "@_silgen_name(\"%s\") func %s() -> Any.Type\ntypealias A_%s = %s\n", n, n, n, t; calls = calls sprintf("same(\"%s\", %s(), A_%s.self)\n", n, n, n) }
  else {
    printf "@_silgen_name(\"%s\") func %s<%s>(_ t: T.Type) -> Any.Type\nfunc s_%s<%s>(_ t: T.Type) -> Any.Type { typealias A = %s; return A.self }\n", n, n, p, n, p, t
    split(p ~ /Hashable/ ? "Int String [Int]" : p ~ /Sequence|Collection/ ? "[Int] String [[Int]]" : p ~ /Error/ ? "E1 E1" : "Int String [Int] OwnC Any", with, " ")
    for (i in with) calls = calls sprintf("same(\"%s of %s\", %s(%s.self), s_%s(%s.self))\n", n, with[i], n, with[i], n, with[i]) } }
END { print calls "print(\"right \\(right), wrong \\(wrong)\")" }' "$T/kinds.txt" > "$O/main.swift"
sed 's/^import Swift$//; s/var \([a-z]\): \([A-Z][a-z]*\)/public var \1: \2/g; s/public class \([A-Za-z<>]*\) {}/public class \1 { public init() {} }/' "$T/types.swift" > "$O/L.swift"
(cd "$O" && xcrun swiftc $FLAGS -parse-as-library -module-name L -emit-module -emit-object L.swift -o L.o &&
    xcrun swiftc $FLAGS -I . -module-name M -Onone main.swift ours.o L.o -o program) || exit 1
perl -e 'alarm 20; exec @ARGV' "$O/program"
