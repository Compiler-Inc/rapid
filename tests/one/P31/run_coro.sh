#!/usr/bin/env bash
# usage: run_coro.sh SEED COUNT [san]   from the root of the tree, on macOS; COUNT from 28 to 400
# P31_OBJECTS: a folder that keeps the objects of the compiler between two runs
set -u
ROOT=$PWD; SEED=$1; N=$2; T=$(mktemp -d); trap 'rm -rf $T' EXIT
FLAGS="-std=c11 -O2 -Wall -Wextra -Werror -Wmissing-prototypes -Wframe-larger-than=65536"
[ "${3-}" = san ] && FLAGS="$FLAGS -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wno-frame-larger-than"
GEN=${CORO_GEN-$T/coro}
if [ ! -x "$GEN" ]; then
  O=${P31_OBJECTS-$T/o}
  . tests/one/P31/objects.sh; one_objects "$O" "$FLAGS" || exit 1
  clang $FLAGS -Wno-missing-prototypes -DABI_TEST_WITH_CORE -Icompiler -Ione -Isdk -Itests/one/abi tests/one/P31/coro.c tests/one/abi/fixture.c $O/*.o -o $GEN || exit 1
fi
cd $T
"$GEN" lib $SEED $N > M.swift && "$GEN" client $SEED $N > client.swift || exit 1
swiftc -O -suppress-warnings -emit-library -emit-module -module-name M M.swift -Xlinker -install_name -Xlinker @rpath/libM.dylib -o libM.dylib || exit 1
SUB=$(nm -gjU libM.dylib | grep 'ciM$' | sed 's/^_//')
ANY=$(nm -gjU libM.dylib | grep 'luir$' | sed 's/^_//')
"$GEN" callee $SEED $N "$SUB" "$ANY" callee.o || exit 1
"$GEN" caller $SEED $N "$SUB" "$ANY" caller.o || exit 1
"$GEN" stock $SEED $N > stock.swift || exit 1
bad=0
clang -O1 -c "$ROOT/tests/one/P31/lent.c" -o lent.o && swiftc lent.o callee.o -L. -lM -lswiftCore -Xlinker -rpath -Xlinker . -o lent && perl -e 'alarm 20; exec @ARGV' ./lent || { bad=1; echo "FAIL lent memory"; }
for O in -Onone -O; do
  swiftc $O -suppress-warnings -parse-as-library -I. -c client.swift -module-name client -o client.o || exit 1
  swiftc $O -suppress-warnings -parse-as-library -I. -c stock.swift -module-name stock -o stock.o || exit 1
  L="-L. -lM -Xlinker -rpath -Xlinker ."
  swiftc client.o stock.o $L -o all_stock && swiftc client.o stock.o callee.o $L -o our_callee &&
  swiftc client.o caller.o $L -o our_caller && swiftc client.o caller.o callee.o $L -o all_ours || exit 1
  perl -e 'alarm 20; exec @ARGV' ./all_stock > expected || { echo "stock program failed"; exit 1; }
  for p in our_callee our_caller all_ours; do
    perl -e 'alarm 20; exec @ARGV' ./$p > got 2> err; rc=$?
    if [ $rc != 0 ] || ! cmp -s expected got; then bad=1; echo "FAIL $p $O seed $SEED rc=$rc $(diff expected got | head -4 | cut -c1-300) $(head -c 300 err)"; fi
  done
  MallocStackLogging=1 leaks -quiet -atExit -- ./all_ours 2>/dev/null | grep -q " 0 leaks for 0 total" || { bad=1; echo "FAIL leaks $O seed $SEED"; }
done
[ $bad = 0 ] && echo "coroutines: seed $SEED, $N types, $(wc -l < expected | tr -d ' ') lines equal at -Onone and -O"
exit $bad
