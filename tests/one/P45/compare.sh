# compare.sh <compiler> <SDK image> <folder>...: compiles Ours.swift of each folder with the new pipeline and main.swift with
# the reference compiler, links them, and compares the output with that of a program built by the reference compiler alone.
C=$(cd "$(dirname "$1")" && pwd)/$(basename "$1"); IMG=$2; shift 2; R=$PWD; bad=0
SDK=$(xcrun --show-sdk-path); T=arm64-apple-macosx26.0; K="-module-name M -target $T -sdk $SDK -suppress-warnings"
for D in "$@"; do
  n=$(basename "$D"); W=$(mktemp -d) || exit 1; cp "$R/$D"/*.swift "$W" || exit 1; cd "$W" || exit 1
  xcrun swiftc $K -Onone -o stock Ours.swift main.swift 2> e1 || { echo "$n: the reference compiler refuses it"; bad=1; }
  "$C" --one=only --one-open=all --sdk-image "$IMG" --target macos --minos 26.0 --sdk 27.3 --module-name M -emit-object Ours.swift main.swift > e2 2>&1
  if [ ! -s Ours.o ]; then echo "$n: refused: $(grep '^Ours' e2 | head -1 | cut -c1-300)"; bad=1
  else
    mv Ours.o ours.o
    if xcrun swiftc -frontend -c $K -o main.o -primary-file main.swift Ours.swift 2> e3 && xcrun swiftc -target $T -o ours main.o ours.o 2> e4; then
      ./stock > stock.txt 2>&1; ./ours > ours.txt 2>&1
      if cmp -s stock.txt ours.txt; then echo "$n: same"; else echo "$n: DIFFERENT"; diff stock.txt ours.txt | head -8 | cut -c1-200; bad=1; fi
    else echo "$n: does not link"; cat e3 e4 2>/dev/null | head -4; bad=1; fi
  fi
  cd "$R" || exit 1; rm -rf "${W:?}"
done
exit $bad
