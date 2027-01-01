#!/bin/bash
# run.sh TREE [CORPUS]: everything for tools/sil_to_ir.c, on a machine for builds. TREE has the objects of `make build/obj/one_test`.
# CORPUS is the folder that corpus.sh fills: its files are checked too, then read by ir_parse and ir_verify with the Swift
# interfaces of the SDK as library.
set -u
here=$(cd "$(dirname "$0")" && pwd); root=$(cd "$here/../../../.." && pwd); tree=$(cd "$1" && pwd) || exit 1
work=$(mktemp -d) || exit 1; trap 'rm -rf "$work"' EXIT
objects=$(cd "$tree" && make -n build/obj/one_test -W tests/one_test.c 2>/dev/null | grep -o 'build/obj/[^ ]*\.o' | sort -u | grep -v one_test.o | sed "s,^,$tree/,")
flags="-std=c11 -Wall -Wextra -Werror -Wpedantic -g -I$root/one -I$root/compiler"
checked="-O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined"
clang $flags $checked "$here/sil_to_ir_test.c" $objects -o "$work/test" || exit 1
clang $flags $checked "$here/break_test.c" $objects -o "$work/break" || exit 1
status=0
"$work/test" ${WRITE:+--write} "$here" "$here"/cases/*.sil ${2:+"$2"/ir/*.ir} || status=1
"$work/break" "$here" || status=1
if [ -n "${2:-}" ]; then
    sdk=$(xcrun --sdk iphonesimulator --show-sdk-path)/usr/lib/swift; i=arm64-apple-ios-simulator.swiftinterface
    clang $flags -O2 "$here/read_back.c" $objects -o "$work/read_back" || exit 1
    bash "$here/library.sh" Swift="$sdk/Swift.swiftmodule/$i" _Concurrency="$sdk/_Concurrency.swiftmodule/$i" > "$work/prelude"
    "$work/read_back" --prelude "$work/prelude" --verify "$2"/ir/*.ir | head -60 | cut -c1-300
fi
exit $status
