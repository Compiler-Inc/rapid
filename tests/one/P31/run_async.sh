#!/usr/bin/env bash
# usage: run_async.sh SEED COUNT [san]   from the root of the tree, on macOS; COUNT up to 400
# ASYNC_GEN: the folder of the test programs, if they are already there. MUTANT=1: only whether the programs still agree
# P31_OBJECTS: a folder that keeps the objects of the compiler between two runs
set -u
ROOT=$PWD; SEED=$1; N=$2; T=$(mktemp -d); trap 'rm -rf $T' EXIT
FLAGS="-std=c11 -O2 -Wall -Wextra -Werror -Wmissing-prototypes -Wframe-larger-than=65536"
[ "${3-}" = san ] && FLAGS="$FLAGS -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wno-frame-larger-than"
GEN=${ASYNC_GEN-$T}
if [ ! -x "$GEN/async_calls" ]; then
  O=${P31_OBJECTS-$T/o}
  . tests/one/P31/objects.sh; one_objects "$O" "$FLAGS" || exit 1
  for t in async_calls async_hops methods; do
    clang $FLAGS -Wno-missing-prototypes -DABI_TEST_WITH_CORE -Icompiler -Ione -Isdk -Itests/one/abi tests/one/P31/$t.c tests/one/abi/fixture.c $O/*.o -o $GEN/$t || exit 1
  done
fi
HOPS=$GEN/async_hops; METHODS=$GEN/methods; GEN=$GEN/async_calls
cd $T || exit 1
run() { perl -e 'alarm 20; exec @ARGV' "$@"; }
"$GEN" lib $SEED $N > lib.swift || exit 1
swiftc -O -suppress-warnings -parse-as-library -emit-library -emit-module -module-name M lib.swift -Xlinker -install_name -Xlinker @rpath/libM.dylib -o libM.dylib || exit 1
"$HOPS" hops.o || exit 1
"$METHODS" methods.o || exit 1
swiftc -O -parse-as-library -enable-library-evolution -emit-library -emit-module -module-name Far "$ROOT/tests/one/P31/methods_far.swift" -Xlinker -install_name -Xlinker @rpath/libFar.dylib -o libFar.dylib || exit 1
L="-L. -lM -Xlinker -rpath -Xlinker ."
bad=0
for O in -Onone -O; do
  swiftc $O -swift-version 5 -suppress-warnings -parse-as-library "$ROOT/tests/one/P31/async_hops.swift" hops.o -o hops || exit 1
  run ./hops > got 2>&1; rc=$?
  { [ $rc = 0 ] && grep -q "^hops: [0-9]* checks$" got; } || { bad=1; echo "FAIL hops $O rc=$rc $(sort got | uniq -c | head -5 | cut -c1-300)"; }
  swiftc $O -swift-version 5 -suppress-warnings -parse-as-library -module-name Near -I. "$ROOT/tests/one/P31/methods.swift" methods.o -L. -lFar -Xlinker -rpath -Xlinker . -o methods || exit 1
  run ./methods > got 2>&1; rc=$?
  { [ $rc = 0 ] && grep -q "^methods: [0-9]* checks$" got; } || { bad=1; echo "FAIL methods $O rc=$rc $(sort got | uniq -c | head -5 | cut -c1-300)"; }
  if [ $O = -Onone ]; then export NO_SPLIT=1; else unset NO_SPLIT; fi
  "$GEN" callee $SEED $N callee.o && "$GEN" caller $SEED $N caller.o || exit 1
  "$GEN" callee $SEED $N callee_lines.o lines && "$GEN" caller $SEED $N caller_lines.o lines || exit 1
  for o in callee_lines.o caller_lines.o; do dwarfdump --verify $o | grep -q "^No errors" || { bad=1; echo "FAIL lines of $o"; }; done
  for what in client work relay; do
    "$GEN" $what $SEED $N > $what.swift || exit 1
    swiftc $O -suppress-warnings -parse-as-library -I. -c $what.swift -module-name $what -o $what.o || exit 1
  done
  swiftc client.o work.o relay.o $L -o all_stock && swiftc client.o callee.o relay.o $L -o our_callee &&
  swiftc client.o work.o caller.o $L -o our_caller && swiftc client.o callee.o caller.o $L -o all_ours &&
  swiftc client.o callee_lines.o caller_lines.o $L -o ours_lines || exit 1
  run ./all_stock > expected || { echo "stock program failed"; exit 1; }
  grep -q "^nodes 0$" expected || { echo "the stock program leaks"; exit 1; }
  for p in our_callee our_caller all_ours ours_lines; do
    run ./$p > got 2> err; rc=$?
    if [ $rc != 0 ] || ! cmp -s expected got; then bad=1; echo "FAIL $p $O seed $SEED rc=$rc $(diff expected got | head -4 | cut -c1-300) $(head -c 300 err)"; fi
  done
  [ "${MUTANT-}" ] && continue
  for p in our_callee our_caller all_ours hops methods; do
    MallocStackLogging=1 leaks -quiet -atExit -- ./$p 2>/dev/null | grep -q " 0 leaks for 0 total" || { bad=1; echo "FAIL leaks $p $O seed $SEED"; }
  done
done
[ $bad = 0 ] && echo "async calls: seed $SEED, $N functions, $(wc -l < expected | tr -d ' ') lines equal at -Onone and -O"
exit $bad
