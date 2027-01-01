#!/usr/bin/env bash
# usage: task_run.sh ROUNDS SEED... [san]   from the root of the tree, on macOS
# P31_OBJECTS: a folder that keeps the objects of the compiler between two runs. TASK_DIR: one that keeps the programs
set -u
ROOT=$PWD; T=$(mktemp -d); trap "rm -rf $T" EXIT
ROUNDS=$1; shift; SEEDS=(); SAN=
for a in "$@"; do if [ "$a" = san ]; then SAN=1; else SEEDS+=("$a"); fi; done
FLAGS="-std=c11 -O2 -Wall -Wextra -Werror -Wmissing-prototypes -Wframe-larger-than=65536"
[ -n "$SAN" ] && FLAGS="$FLAGS -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wno-frame-larger-than"
O=${P31_OBJECTS-$T/o}
. tests/one/P31/objects.sh; one_objects "$O" "$FLAGS" || exit 1
clang $FLAGS -DABI_TEST_WITH_CORE -Icompiler -Ione -Isdk -Itests/one/abi \
  tests/one/P31/task_probes.c tests/one/abi/fixture.c $O/*.o -o $T/probes || exit 1
PROBES=$T/probes
[ -n "${TASK_DIR-}" ] && T=$TASK_DIR && mkdir -p $T       # the programs stay for a closer look
cd $T
$PROBES ours.o || { echo "our side was refused"; exit 1; }
S="$ROOT/tests/one/P31"
clang -O1 -c $S/task_record.c -o record.o || exit 1
ALIASES=; for n in Int String Big Object Frail; do for f in create resume resume_throwing local; do
  ALIASES="$ALIASES -Xlinker -alias -Xlinker _t_$f -Xlinker _t_${f}_$n"; done; done
for n in Int String Big Object Frail; do for f in value let lets wait; do for t in "" _throwing; do for s in "" Tu; do
  ALIASES="$ALIASES -Xlinker -alias -Xlinker _w_$f${t}$s -Xlinker _w_$f${t}_$n$s"; done; done; done; done
ALIASES="$ALIASES -Xlinker -alias -Xlinker _t_create -Xlinker _t_create_Void"
bad=0
for opt in -Onone -O; do
  F="-swift-version 5 -suppress-warnings -enable-builtin-module -parse-as-library"
  swiftc $opt $F -c $S/task_client.swift -module-name client -o client.o || exit 1
  swiftc $opt $F -c $S/task_stock.swift -module-name stock -o stock.o || exit 1
  swiftc client.o stock.o record.o $ALIASES -o with_stock && swiftc client.o ours.o record.o -o with_ours || exit 1
  for seed in "${SEEDS[@]}"; do
    for p in with_stock with_ours; do
      perl -e 'alarm 20; exec @ARGV' ./$p $seed $ROUNDS > $p.out 2> $p.err || { bad=1; echo "FAIL $p $opt seed $seed: $? $(tail -c 300 $p.err)"; }
    done
    cmp -s with_stock.out with_ours.out || { bad=1; echo "FAIL $opt seed $seed"; diff with_stock.out with_ours.out | head -6 | cut -c1-300; }
    tail -1 with_ours.out | grep -q '^alive 0$' || { bad=1; echo "FAIL objects left $opt seed $seed: $(tail -1 with_ours.out)"; }
  done
  for p in with_stock with_ours; do
    MallocStackLogging=1 perl -e 'alarm 60; exec @ARGV' leaks -quiet -atExit -- ./$p ${SEEDS[0]} 2 > $p.leaks 2>&1
    grep -q " 0 leaks for 0 total" $p.leaks || { bad=1; echo "FAIL leaks $p $opt"; grep -A12 "leaks for\|ROOT LEAK\|STACK OF" $p.leaks | head -40 | cut -c1-200; }
  done
done
[ $bad = 0 ] && echo "tasks: ${#SEEDS[@]} seeds, $ROUNDS rounds, $(wc -l < with_ours.out | tr -d ' ') lines equal at -Onone and -O"
exit $bad
