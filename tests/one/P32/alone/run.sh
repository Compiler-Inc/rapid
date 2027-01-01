#!/bin/bash
# run.sh <repository>: builds make.c with the sanitizers, compiles both sides and compares them.
set -eu
H=$(cd "$(dirname "$0")" && pwd); R=$(cd "$1" && pwd); O=$(mktemp -d "$PWD/p32.XXXXXX"); trap 'rm -rf "$O"' EXIT
W="-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -fsanitize=address,undefined"
I="-I$R/one -I$R/compiler -I$R/sdk -I$H"
cd "$O"
for f in "$R"/one/{one,em_builtin,em_builtin_int,em_builtin_fp,em_builtin_mem,em_builtin_atomic,em_stubs,query_stubs,lw_stubs,rq,rq_table}.c "$R"/compiler/{arena,lexer,parser,ast}.c "$H"/{make,cases,frame}.c; do
  [ -f "$f" ] && clang $W $I -c "$f" &
done; wait
clang -fsanitize=address,undefined ./*.o -o make
./make object our.o; ./make swift > ref.swift; ./make table > table.inc
xcrun swiftc -parse-stdlib -parse-as-library -Onone -module-name P32 -c ref.swift -o ref.o 2> swift.txt || { head -c 1500 swift.txt; exit 1; }
clang -std=c11 -O1 -Wall -Wextra -Werror -I. -I"$H" "$H"/drive.c our.o ref.o -L"$(xcrun --show-sdk-path)/usr/lib/swift" -framework CoreFoundation -o drive
./drive
