#!/usr/bin/env bash
# usage: tests/stress/run.sh SEEDS [FEATURE | FEATURE/CASE]...     from the root of the tree, on macOS
# Builds the cases with our compiler and the stock one, linked both ways at -Onone and -O, and runs every program SEEDS
# times under a scheduler that makes trouble. See tests/stress.c.
#   IMAGE  the SDK image      MODE  the language mode (6)      CACHE  the stock objects of link_diff
#   FIRST  the first seed (1)      JOBS  programs at once (6)
# The programs with planted faults are part of every run: if one of the faults is not found, the run counts for nothing.
set -u
SEEDS=$1; shift
T=$(mktemp -d); trap 'rm -rf $T' EXIT
C="clang -std=c11 -O2 -Wall -Wextra -Werror"
SDK=$(xcrun --sdk macosx --show-sdk-path)
$C tests/link_diff.c -o $T/link_diff && $C tests/stress.c -o $T/stress || exit 3
$C -dynamiclib tests/stress/chaos.c -o $T/chaos.dylib -isysroot "$SDK" -L "$SDK/usr/lib/swift" -lswift_Concurrency || exit 3
build() { # corpus, programs, names
  local corpus=$1 to=$2; shift 2
  $T/link_diff --rapidc compiler/rapidc_v6 --sdk-table sdk/ios_sim_swift_sdk_full.bin --sdk-image "$IMAGE" --one all \
    --swift-version "${MODE:-6}" ${CACHE:+--cache "$CACHE"} --corpus "$corpus" --programs "$to" "$@" > "$to.log" 2>&1
  local r=$?
  grep -E '^(FAIL|BROKEN)' "$to.log" | cut -c1-300
  grep '^FEATURES' "$to.log" || { tail -3 "$to.log"; return 3; }
  return $r
}
build tests/stress/planted $T/planted & planted=$!
build tests/features $T/programs "$@"; built=$?
wait $planted || { echo "the cases with planted faults do not build or run"; exit 2; }
[ $built = 3 ] && exit 3
$T/stress --chaos $T/chaos.dylib --seeds "$SEEDS" --first "${FIRST:-1}" --jobs "${JOBS:-6}" --planted $T/planted $T/programs
r=$?
[ $r = 0 ] && exit $built
exit $r
