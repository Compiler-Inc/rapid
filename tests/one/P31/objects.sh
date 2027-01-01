# Sourced by the three suites of this folder, in the root of the tree: `one_objects DIR FLAGS` compiles the sources that the
# Makefile gives the tests of one/ into DIR/*.o, only those that are older than what they include. The functions that
# tests/one/abi/fixture.c or a test brings itself are weak in them.
one_objects() {
  local srcs; mkdir -p "$1"; export OBJECTS=$1 OBJECT_FLAGS=$2
  srcs=$(make -pn one_test 2>/dev/null | sed -n 's/^ONE_SRCS := //p')
  [ -n "$srcs" ] || { echo "no list of sources"; return 1; }
  # objects of sources that are gone, or of other flags, may not stay
  [ "$(cat "$1/flags" 2>/dev/null)" = "$2 $srcs" ] || { rm -f "$1"/*.o "$1"/*.d; echo "$2 $srcs" > "$1/flags"; }
  echo $srcs | xargs -P 6 -n 1 bash -c 'o=$OBJECTS/$(echo $0 | tr / _)
    [ -f $o.o ] && [ -f $o.d ] && [ -z "$(find $(sed "s/^[^:]*://; s/\\\\\$//" $o.d) -newer $o.o 2>&1)" ] && exit 0
    case $0 in one/*) first="-Wpedantic -include tests/one/P31/fixture_first.h";; *) first=;; esac
    clang $OBJECT_FLAGS -Icompiler -Isdk -Ione $first -MMD -MF $o.d -c $0 -o $o.tmp && mv $o.tmp $o.o'
}
