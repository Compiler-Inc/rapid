#!/bin/bash
# Synthetic driver, frontend and audit checks. Usage: test_mixed_swiftc.sh <compiler> <host SDK image>
set -eu -o pipefail
[ "$#" = 2 ] || { echo "usage: $0 <compiler> <host SDK image>" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd -P)
compiler=$(cd "$(dirname "$1")" && pwd -P)/$(basename "$1")
image=$(cd "$(dirname "$2")" && pwd -P)/$(basename "$2")
[ -x "$compiler" ] && [ -r "$image" ] || exit 2
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
stock=$(dirname "$(xcrun --find swiftc)")
target=$("$stock/swiftc" -print-target-info | jq -er '.target.triple')
tmp=$(mktemp -d)
trap 'rm -rf "${tmp:?}"' EXIT
mkdir "$tmp/space in path"
cd "$tmp/space in path"
root=$(pwd -P)
mkdir bin images
xcrun clang -std=c11 -Wall -Wextra -Werror "$here/mixed_swiftc.c" -o bin/swiftc
cp bin/swiftc bin/swift-frontend
front=$root/bin/swift-frontend
driver=$root/bin/swiftc
die() { echo "FAILED $*" >&2; exit 1; }
fail() {
  if "$@" > "$root/unexpected.log" 2>&1; then
    cat "$root/unexpected.log" >&2
    die "unexpected success: $*"
  fi
}
# Exercise setup failures before the build tool is ever called.
mkdir -p input dependencies used/src used/dd used/packages
for dir in used/src used/dd used/packages; do echo keep > "$dir/sentinel"; done
ln -s "$root/used" linked-work
ln -s "$root/input" linked-project
ln -s "$root/nonexistent" dangling
for path in used linked-work dangling input input/new linked-project/new dependencies/new; do
  fail bash "$here/whole_app.sh" input - "$compiler" "$path" --packages dependencies
done
for dir in used/src used/dd used/packages; do grep -qx keep "$dir/sentinel"; done
fail bash "$here/whole_app.sh" - - - nonexistent --report
[ ! -e nonexistent ] && [ ! -e input/new ] && [ ! -e dependencies/new ] || die 'unexpected directory created'
[ -L dangling ] && [ -L linked-work ] || die 'symlink removed'
echo 'occupied and overlapping work paths preserved'
settings() {
  {
    printf 'stock %s\nours %s\nsdk %s\nimages %s\nledger %s\n' "$stock" "$compiler" "$image" "$root/images" "$work/ledger"
    [ "$1" = mixed ] || printf 'only %s\n' "$1"
  } > "$root/bin/mixed.conf"
  printf '0 %s\n' "$1" > "$work/build.status"
}
setup() {
  work=$root/$1
  dd=$work/dd/Build/Intermediates.noindex
  mkdir -p "$dd"
  map=$dd/M-OutputFileMap.json
  a=$dd/First.o
  b=$dd/Second.o
  jq -n --arg s "$first" --arg t "$second" --arg a "$a" --arg b "$b" \
    '{($s):{object:$a},($t):{object:$b}}' > "$map"
}
report() { bash "$here/whole_app.sh" - - - "$work" --report "$@"; }
compile() {
  "$driver" -c -module-name M -swift-version "$mode" -target "$target" -sdk "$SDKROOT" -output-file-map "$map" "$first" "$second"
}
first=$root/First.swift
second=$root/Second.swift
echo 'public func first() -> Int { 42 }' > "$first"
echo 'public func second() -> Int { first() + 1 }' > "$second"
for mode in 5 6; do
  setup strict-$mode
  settings ours
  flags=(-frontend -sdk "$SDKROOT" -swift-version "$mode" -module-name M)
  "$stock/swift-frontend" "${flags[@]}" -c "$first" -o "$work/whole.o"
  "$stock/swift-frontend" "${flags[@]}" -c -primary-file "$first" -primary-file "$second" -o "$work/a.o" -o "$work/b.o"
  "$stock/swift-frontend" "${flags[@]}" -c -primary-file "$first" -o "$work/single.o"
  "$driver" --version > /dev/null
  fail "$front" "${flags[@]}" -c "$first" -o "$a"
  fail "$driver" "${flags[@]}" -emit-object -primary-file "$first" -o "$a"
  fail "$front" "${flags[@]}" -c -primary-file "$first" -primary-file "$second" -o "$a" -o "$b"
  fail "$driver" -c "$first" -o "$a"
  fail "$driver" -emit-object "$first" -o "$a"
  fail "$driver" -c -module-name M -output-file-map "$map"
  fail "$driver" "$first" -Xcc -version -o "$a"
  fail env MIXED_SWIFTC_WORK= "$front" "${flags[@]}" -c -primary-file "$first" -o "$a"
  [ ! -e "$a" ] && [ ! -e "$b" ] || die "strict fallback"
  ! grep -q $'^file\tstock\t' "$work/ledger" || die 'uncovered object recorded as stock'
  mv "$work/ledger" "$work/negatives"
  compile
  [ -s "$a" ] && [ -s "$b" ] || die "positive build"
  # This control uses a stock interface and linker. Only the two library objects are ours.
  "$stock/swiftc" -swift-version "$mode" -module-name M -emit-module -emit-module-path "$work/M.swiftmodule" "$first" "$second"
  printf 'import M\nprint(second())\n' > "$work/main.swift"
  "$stock/swiftc" -swift-version "$mode" -I "$work" "$work/main.swift" "$a" "$b" -o "$work/check"
  actual=$(perl -e 'alarm 20; exec { $ARGV[0] } @ARGV or die $!' "$work/check") || die "cannot run linked object check"
  [ "$actual" = 43 ] || die "linked object behavior"
  echo 'untouched' > "$work/total"
  report > "$work/positive"
  grep -qx 'untouched' "$work/total"
  [ ! -e "$work/objects" ] && [ ! -e "$work/problems" ] || die 'report wrote to its input'
  grep -q 'TOTAL objects=2 ours=2 stock=0 nobody=0 unknown=0' "$work/positive"
  fail report --only stock
  fail report --only our
  cp "$work/ledger" "$work/good"
  cp "$map" "$work/good-map"
  stage=$(awk -F'\t' '$1=="finish" { print $4 }' "$work/good")
  [ -n "$stage" ] && [ -s "$stage/0.o" ] || die "missing stage"
  cp "$b" "$a"; cp "$stage/0.o" "$b"
  fail report
  grep -q 'unknown=2' "$root/unexpected.log" || die 'swapped outputs must both fail attribution'
  cp "$stage/0.o" "$a"; cp "$stage/1.o" "$b"
  mv "$a" "$work/independent.o"
  ln -s "$stage/0.o" "$a"; fail report; unlink "$a"
  ln "$stage/0.o" "$a"; fail report; unlink "$a"
  mv "$work/independent.o" "$a"
  : > "$a"; fail report; grep -q 'nobody=1' "$root/unexpected.log"; cp "$stage/0.o" "$a"
  printf '65 ours\n' > "$work/build.status"; fail report; settings ours
  awk -F'\t' '$1!="step"' "$work/good" > "$work/ledger"; fail report
  awk -F'\t' '$1!="finish"' "$work/good" > "$work/ledger"; fail report
  cp "$work/good" "$work/ledger"
  awk -F'\t' '$1=="file" {print;exit}' "$work/good" >> "$work/ledger"; fail report
  cp "$work/good" "$work/ledger"
  echo '{' > "$map"; fail report
  : > "$map"; fail report
  echo '{"X.swift":{}}' > "$map"; fail report
  cp "$work/good-map" "$map"
  cp "$a" "$dd/Extra.o"; fail report; mv "$dd/Extra.o" "$work/Extra.o"
  report > /dev/null
  (
    mkdir "$dd/second"
    map=$dd/second/M-OutputFileMap.json
    a=$dd/second/First.o; b=$dd/second/Second.o
    jq --arg a "$a" --arg b "$b" --arg s "$first" --arg t "$second" \
      '.[$s].object=$a | .[$t].object=$b' "$work/good-map" > "$map"
    compile
    report > "$work/repeated"
    grep -q 'objects=4 ours=4 .*modules=2 all_objects_ours=2' "$work/repeated"
    grep -q 'SOURCES distinct=2 only_ours=2' "$work/repeated"
    : > "$b"
    fail report
    mv "$dd/second" "$work/other-target"
  )
  cp "$work/good" "$work/ledger"
  printf 'step\tstock\tM\tobject of a whole module\t\n' >> "$work/ledger"; fail report
  cp "$work/good" "$work/ledger"
  # A retry of the same map must not serve the objects from the first build.
  cp "$root/bin/mixed.conf" "$work/config"
  printf 'ours /usr/bin/false\n' >> "$root/bin/mixed.conf"
  fail compile
  printf 'ours /usr/bin/true\n' >> "$root/bin/mixed.conf"
  fail compile
  cp "$work/config" "$root/bin/mixed.conf"
  mkdir "$work/silent"
  ln -s /usr/bin/true "$work/silent/swiftc"
  printf 'stock %s\n' "$work/silent" >> "$root/bin/mixed.conf"
  fail compile
  settings ours
  mkdir "$work/stale"
  cp "$a" "$work/stale/0.o"
  echo -n M > "$work/stale/module"
  fail env MIXED_SWIFTC_WORK="$work/stale" "$front" "${flags[@]}" -c -primary-file "$first" -o "$work/fake.o"
  printf '%s\n' "$first" > "$work/stale/sources"
  printf '0\tfile\trefused\t-\t1\t0\t-\t\n' > "$work/stale/reasons"
  fail env MIXED_SWIFTC_WORK="$work/stale" "$front" "${flags[@]}" -c -primary-file "$first" -o "$work/fake.o"
  for option in -emit-const-values-path -emit-localized-strings-path -supplementary-output-file-map -primary-filelist -emit-module-path; do
    fail env MIXED_SWIFTC_WORK="$stage" "$front" "${flags[@]}" -c -primary-file "$first" "$option" "$work/aux" -o "$work/fake.o"
  done
  fail env MIXED_SWIFTC_WORK="$stage" "$front" "${flags[@]}" -c -primary-file "$first" "-emit-module-path=$work/aux" -o "$work/fake.o"
  fail env MIXED_SWIFTC_WORK="$stage" "$front" "${flags[@]}" -c -primary-file "$first" -primary-file "$second" -o "$work/fake.o" -o "$work/fake2.o"
  fail env MIXED_SWIFTC_WORK="$stage" "$front" "${flags[@]}" -c "$first" -o "$work/fake.o"
  fail env MIXED_SWIFTC_WORK="$stage" "$front" "${flags[@]}" -c -primary-file "$work/Other.swift" -o "$work/fake.o"
  [ ! -e "$work/fake.o" ] || die "unsupported supplementary or stale output"
  settings stock
  : > "$work/ledger"
  compile
  report > "$work/control"
  grep -q 'TOTAL objects=2 ours=0 stock=2 nobody=0 unknown=0' "$work/control"
  echo "mode $mode: exclusive, stock and audit cases passed"
done

# An inherited conformance need not name the protocol in the primary file.
printf 'public protocol Listed {}\npublic protocol Named: Listed { static var title: String { get } }\n' > "$first"
echo 'public struct Through: Named { public static let title: String = "through" }' > "$second"
echo '["Listed"]' > "$root/protocols"
for mode in 5 6; do
  setup aux-$mode
  settings mixed
  jq --arg a "$a.values" --arg b "$b.values" --arg s "$first" --arg t "$second" \
    '.[$s]["const-values"]=$a | .[$t]["const-values"]=$b' "$map" > "$work/map"
  mv "$work/map" "$map"
  args=(-c -swift-version "$mode" -module-name M -sdk "$SDKROOT" -output-file-map "$map"
        -emit-const-values -Xfrontend -const-gather-protocols-file -Xfrontend "$root/protocols" "$first" "$second")
  "$stock/swiftc" "${args[@]}"
  mv "$b.values" "$work/reference"
  grep -q 'M.Through' "$work/reference"
  "$driver" "${args[@]}"
  cmp "$work/reference" "$b.values" || die "missing inherited conformance"
  report > "$work/mixed"
  grep -q $'^step\tstock\tM\tauxiliary outputs\t' "$work/ledger" || die 'auxiliary work must be recorded'
  fail report --only ours
  echo "mode $mode: inherited constants matched stock"
done

# Transitive re-import of the first imported module must not pass --module-image twice.
setup dedup-images
settings ours
mkdir -p "$root/dedup" "$root/images/$target"
base_swift=$root/dedup/Base.swift
mid_swift=$root/dedup/Mid.swift
top_swift=$root/dedup/Top.swift
echo 'public struct BaseVal { public init() {} }' > "$base_swift"
printf 'import Base\npublic struct MidVal { public let b = BaseVal(); public init() {} }\n' > "$mid_swift"
printf 'import Base\nimport Mid\npublic func makePair() -> (BaseVal, MidVal) { (BaseVal(), MidVal()) }\n' > "$top_swift"
for mod in Base Mid Top; do
  src="$root/dedup/$mod.swift"
  obj="$dd/$mod.o"
  mmap="$dd/$mod-OutputFileMap.json"
  jq -n --arg s "$src" --arg o "$obj" '{($s):{object:$o}}' > "$mmap"
  "$driver" -c -module-name "$mod" -swift-version 5 -target "$target" -sdk "$SDKROOT" -I "$dd" -output-file-map "$mmap" "$src"
  "$stock/swiftc" -swift-version 5 -module-name "$mod" -emit-module -emit-module-path "$dd/$mod.swiftmodule" -I "$dd" "$src"
done
top_stage=$(awk -F'\t' '$1=="finish" && $3=="Top" { print $4 }' "$work/ledger")
[ -n "$top_stage" ] && [ -s "$top_stage/words" ] || die 'missing Top compiler command record'
base_img_count=$(grep -cF "$root/images/$target/Base.rmi" "$top_stage/words")
[ "$base_img_count" = 1 ] || die "expected 1 Base.rmi argument, got $base_img_count"
echo 'dedup-images: transitive first import passed --module-image once'
