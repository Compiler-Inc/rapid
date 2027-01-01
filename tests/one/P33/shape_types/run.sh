#!/bin/sh
# run.sh <SDK image> [test_shape]: compares names and shapes of any P<Int> with those of the stock compiler, then runs a
# program of two images. One has the shapes of the stock compiler and the other ours, and the runtime has to find the same
# metadata for both, whoever is asked first.
set -e
image=$1
test=${2:-build/obj/tests/one/P33/test_shape}
here=$(dirname "$0")
work=$(mktemp -d "${TMPDIR:-/tmp}/shape.XXXXXX")
trap 'rm -rf "$work"' EXIT
flags="-target arm64-apple-macosx26.0 -sdk $(xcrun --sdk macosx --show-sdk-path) -Onone -suppress-warnings -module-cache-path $work/cache"
cp "$here"/*.swift "$here/ours.c" "$work"
objects() { xcrun swiftc -c -parse-as-library $flags -module-name M "$@"; }
(cd "$work" && objects shapes.swift -o shapes.o && objects hidden.swift -o hidden.o &&
    objects -enable-testing hidden.swift -o testing.o)
"$test" "$image" "$work"

cd "$work"
{
    echo 'import L'
    echo '@_silgen_name("ours_type") func ours(_ i: Int, _ open: UnsafeRawPointer?) -> UnsafeRawPointer?'
    echo 'nonisolated(unsafe) var right = 0, wrong = 0'
    echo 'let first = CommandLine.arguments[1] == "ours"'
    echo 'func check(_ name: String, _ i: Int, _ open: UnsafeRawPointer?, _ stock: () -> Any.Type) {'
    echo '    let early = first ? ours(i, open) : nil'
    echo '    let want = unsafeBitCast(stock(), to: UnsafeRawPointer.self), got = early ?? ours(i, open)'
    echo '    if want == got { right += 1 } else { wrong += 1; print("WRONG \(name): \(stock())") }'
    echo '}'
    echo 'func open<T>(_ t: T.Type) {'
    echo '    let o = unsafeBitCast(Open<T>.self, to: UnsafeRawPointer.self)'
    sed -n 's/^    public var \(b[0-9]*\): \(.*\)$/\1 \2/p' shapes.swift | awk '{ n = $1; $1 = ""; printf "    check(\"%s\", %d, o) { typealias This = %s; return This.self }\n", n, NR - 1, $0 }'
    echo '}'
    sed -n 's/^    public var \(a[0-9]*\): \(.*\)$/\1 \2/p' shapes.swift | awk '{ n = $1; $1 = ""; printf "check(\"%s\", %d, nil) { typealias This = %s; return This.self }\n", n, NR - 1, $0 }'
    echo 'open(Int.self); open(S.self); open((any PA<Int>).self)'
    echo 'print("the same \(right), others \(wrong)")'
} > main.swift
cp shapes.swift L.swift
xcrun swiftc $flags -parse-as-library -module-name L -emit-module -emit-library L.swift -o libL.dylib -Xlinker -install_name -Xlinker "$work/libL.dylib"
xcrun clang -std=c11 -Wall -Wextra -Werror -c -target arm64-apple-macosx26.0 ours.c -o shim.o
xcrun swiftc $flags -emit-library shim.o ours_library.o libL.dylib -lswiftCore -o libours.dylib -Xlinker -install_name -Xlinker "$work/libours.dylib"
xcrun swiftc $flags -I . -module-name Main main.swift libL.dylib libours.dylib -o main
for who in stock ours; do
    echo "$who first"
    perl -e 'alarm 20; exec @ARGV' ./main $who > "$who.txt" || { cat "$who.txt"; exit 1; }
    cat "$who.txt"
    ! grep -q WRONG "$who.txt"
done
