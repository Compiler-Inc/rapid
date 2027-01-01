#!/bin/bash
# run_ir.sh <repository> <objects>: the cases of run.sh again, but as IR text through the reader, the verifier, the real
# frame and the emitter. <objects> is the folder where `make one_test SAN=1` puts them (build/san). Cases that need the
# metadata of a type of the library are left out.
set -eu
H=$(cd "$(dirname "$0")" && pwd); R=$(cd "$1" && pwd); B=$(cd "$2" && pwd)
O=$(mktemp -d "$PWD/p32.XXXXXX"); trap 'rm -rf "$O"' EXIT
cd "$O"
clang -std=c11 -g -Wall -Wextra -Werror -I"$R"/one -I"$R"/compiler -I"$R"/sdk -I"$H" "$H"/{make,cases,frame}.c \
  "$R"/one/{one,em_builtin,em_builtin_int,em_builtin_fp,em_builtin_mem,em_builtin_atomic,em_stubs,query_stubs,lw_stubs,rq,rq_table}.c \
  "$R"/compiler/{arena,lexer,parser,ast}.c -o make
./make ir > cases.ir; ./make swift > ref.swift; ./make table ir > table.inc
clang -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$R"/one -I"$R"/compiler -I"$R"/sdk "$H"/emit.c \
  $(find "$B" -name "*.o" ! -path "*/tests/*") -Wl,-dead_strip -o emit
./emit cases.ir our.o || exit 1
xcrun swiftc -parse-stdlib -parse-as-library -Onone -module-name P32 -c ref.swift -o ref.o 2> swift.txt || { head -c 1500 swift.txt; exit 1; }
clang -std=c11 -O1 -Wall -Wextra -Werror -I. -I"$H" "$H"/drive.c our.o ref.o -L"$(xcrun --show-sdk-path)/usr/lib/swift" -framework CoreFoundation -o drive
./drive
# Types that need declarations.
clang -std=c11 -Wall -Wextra -Werror "$H"/types.c -o types && ./types > types.ir
./emit types.ir types.o "$R"/tests/one/prelude.swift || exit 1
clang -std=c11 -Wall -Wextra -Werror -DASK "$H"/types.c types.o -L"$(xcrun --show-sdk-path)/usr/lib/swift" -o ask
./ask
