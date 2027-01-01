#!/bin/bash
# Cold package controls, including generated source and duplicate test names.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/objects.sh"
t=$(mktemp -d "$PWD/.package-check.XXXXXX")
trap 'rm -rf "${t:?}"' EXIT
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
export SRC=$t/src
mkdir -p "$SRC/Local/Sources/Local" "$SRC/Local/Tests/Checks"
cat > "$SRC/Local/Sources/Local/Value.swift" <<'EOF'
func increment(_ value: Int) -> Int { value + 1 }
EOF
cat > "$SRC/Local/Tests/Checks/Checks.swift" <<'EOF'
@testable import Local
import XCTest
import Testing
final class Control: XCTestCase {
    func testIncrement() { XCTAssertEqual(increment(1), 2) }
}
@Test func runner() { #expect(increment(2) == 3) }
@Test(.disabled("control")) func skipped() {}
@Suite struct A { @Test func same() {} }
@Suite struct B { @Test func same() {} }
EOF
for run in 5-debug 6-debug 6-release; do
  mode=${run%-*}
  printf 'tiny\tLocal\tpractice\ttiny\t-j 2 -c %s\n' "${run#*-}" > "$t/set"
  export OUT=$t/run$run
  cat > "$SRC/Local/Package.swift" <<EOF
// swift-tools-version:6.0
import PackageDescription
let package = Package(name: "Local", platforms: [.macOS(.v14)],
    targets: [.target(name: "Local"), .testTarget(name: "Checks", dependencies: ["Local"])],
    swiftLanguageModes: [.v$mode])
EOF
  s=$OUT/stock/tiny; o=$OUT/ours/tiny
  for step in stock ours table; do bash "$here/whole.sh" "$t/set" "$step"; done
  if [ "$(cat "$o/state")" != same ]; then
    tail -12 "$s/build.log" "$o/build.log" "$s/audit.log" "$o/audit.log" "$s/test.log" "$o/test.log" || :
    for p in plan links; do diff -u "$s/control.$p" "$o/ours.$p" || :; done
    diff -u "$o/stock.events" "$o/ours.events" || :
    exit 1
  fi
  [ "$(grep -c '^passed ' "$o/results")" = 4 ]
  [ "$(grep -c '^passed Test same()' "$o/results")" = 2 ]
  [ "$(grep -c '^skipped ' "$o/results")" = 1 ]
  [ "$(grep -c '^testSkipped' "$o/ours.events")" = 1 ]
  [ "$(awk 'END {print NR}' "$o/objects")" = 3 ]
  grep -q $'\t4/5\tsame\t0\t0$' "$OUT/table.tsv"
  # Compiling all objects is insufficient when a link silently omits one.
  for w in "$o"/cmd/*/; do
    [ "$(cat "$w/kind")" = link ] || continue
    cp "$w/expanded" "$t/full"
    perl -0 -pe 'BEGIN { $drop = 1 } if ($drop && $_ eq "object\0") {
      $drop = 0; scalar <>; $_ = "" }' "$t/full" > "$w/expanded"
    if audit_objects "$s" "$o"; then echo "missed omitted link input" >&2; exit 1; fi
    cp "$t/full" "$w/expanded"
    audit_objects "$s" "$o"
    break
  done
  product=$o/build/$(head -1 "$o/ours.links" | cut -f1)
  cp "$product" "$t/product"
  echo changed >> "$product"
  bash "$here/whole.sh" "$t/set" table > "$t/recheck"
  grep -q $'\tstale\t0\t0$' "$OUT/table.tsv"
  cp "$t/product" "$product"
  echo 1 > "$s/test.code"
  bash "$here/whole.sh" "$t/set" table > "$t/recheck"
  grep -q $'\tstale\t1\t0$' "$OUT/table.tsv"
  touch "$o/build/extra.o"
  if audit_objects "$s" "$o"; then echo "missed unrecorded object" >&2; exit 1; fi
  rm "$o/build/extra.o"
  echo changed >> "$(head -1 "$o/objects")"
  if audit_objects "$s" "$o" 2> "$t/audit.err"; then echo "missed replaced object" >&2; exit 1; fi
  grep -q 'unverified object' "$t/audit.err"
  echo "$run cold package, controls and object audit passed"
done
