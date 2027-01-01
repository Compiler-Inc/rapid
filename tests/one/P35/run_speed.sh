#!/bin/bash
# run_speed.sh <tree> [sizes]: milliseconds for the records + for asking what conforms to what, for inputs of several shapes. Twice the size must not
# take more than about twice the time. Built like the compiler that ships: -O2, no sanitizers.
tree=$1; shift; here=$(cd "$(dirname "$0")" && pwd); cd "$here" || exit 1
out=${OUT:-/tmp/p35}/speed; mkdir -p "$out/input" || exit 1
OUT=$out SAN= FLAGS=-O2 ./run.sh "$tree" build || exit 1
[ $# -gt 0 ] || set -- 1000 2000 4000
shape() {
    awk -v shape="$1" -v n="$2" 'BEGIN {
        print "import Foundation"
        if (shape == "classes") for (i = 0; i < n; i++) printf "class C%d: NSObject { @objc var a: Int = 0; @objc var b: String = \"\"; @objc func f%d(_ x: Int, with y: String) -> Bool { true }; @objc func g(h: @escaping (Int) -> Void) {} }\n", i, i
        if (shape == "methods") { print "class C: NSObject {"; for (i = 0; i < n; i++) printf "  @objc func f%d(_ x: Int, with y: String) -> Bool { true }\n", i; print "}" }
        if (shape == "plain") { print "class C: NSObject {"; for (i = 0; i < n; i++) printf "  func f%d(_ x: Int) {}\n", i; print "}" }
        if (shape == "inits") { print "class B: NSObject {"; print "  override init() { super.init() }"; for (i = 0; i < n; i++) printf "  @objc init(a%d: Int) { super.init() }\n", i; print "}\nclass C: B {"; for (i = 0; i < n; i++) printf "  override init(a%d: Int) { super.init(a%d: a%d) }\n", i, i, i; print "  override init() { super.init() }\n}" }
        if (shape == "wide") { print "class B: NSObject {"; for (i = 0; i < n; i++) printf "  var a%d: Int = 0\n", i; print "}"; for (i = 0; i < n; i++) printf "class C%d: B {}\n", i }
        if (shape == "deep") { print "class C0: NSObject {}"; for (i = 1; i < n; i++) printf "class C%d: C%d { @objc func f%d() {} }\n", i, i - 1, i }
        if (shape == "extensions") { print "class C: NSObject {}"; for (i = 0; i < n; i++) printf "@objc protocol P%d { func p%d() }\nextension C: P%d { func p%d() {} }\n", i, i, i, i }
        if (shape == "protocols") for (i = 0; i < n; i++) printf "@objc protocol P%d%s { func p%d(_ x: String); @objc optional var q%d: Int { get } }\n", i, i ? ": P" int((i - 1) / 2) : "", i, i
        if (shape == "adopts") { for (i = 0; i < n; i++) printf "@objc protocol P%d { func p%d() }\n", i, i; printf "class C: NSObject"; for (i = 0; i < n; i++) printf ", P%d", i; print " {"; for (i = 0; i < n; i++) printf "  func p%d() {}\n", i; print "}" }
    }'
}
for s in classes methods plain inits wide deep extensions protocols adopts; do
    printf '%-11s' $s
    for n in "$@"; do
        shape $s "$n" > "$out/input/in.swift"
        t=$(P35_TIME=1 perl -e 'alarm 25; exec @ARGV' "$out/P35" "$tree/tests/one/prelude.swift" library.swift "$out/input/in.swift" "$out/input/in.o" 2>"$out/input/in.log") || t="over 25 s"
        [ -s "$out/input/in.log" ] && t="$t (refused: $(head -1 "$out/input/in.log" | cut -c1-60))"
        printf ' %6s: %-10s' "$n" "$t"
    done; echo
done
