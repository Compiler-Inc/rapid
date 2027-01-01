#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <macOS SDK image>: where the new path decides, nothing else writes. A wrong program ends
# with an error and leaves no file behind, whatever was asked for; a right one is written. One line for each fault.
set -uo pipefail
[ $# -eq 3 ] || { sed -n 2,3p "$0"; exit 2; }
compiler=$1 table=$2 image=$3 sdk=$(xcrun --sdk macosx --show-sdk-path)
# Whether a call that names no path takes the new one: one/one_caps.def says so.
if grep -q '^ONE_CAP(BASE, .* OPEN)' "$(dirname "$0")/../../../one/one_caps.def"; then turned=1 all=""; else turned="" all="--one-open=all"; fi
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
cd "$work" || exit 1
cat > right.swift <<'S'
public struct P { public var a: Int; public init(a: Int) { self.a = a }; public func sum(_ b: Int) -> Int { a + b } }
public func twice(_ a: Int) -> Int { a * 2 }
S
echo 'public func f() -> Int { "a" }' > wrong.swift
printf 'public func half(_ total: Double, _ all: [Int]) -> Double { total / all.count }\n' > mixed.swift
cat > stored.swift <<'S'
protocol Holder { var n: Int { get } }
struct Small: Holder { let n: Int }
public func last() -> Int { var h: any Holder = Small(n: 1); h = Small(n: h.n + 1); return h.n }
S
printf 'import SwiftUI\nstruct AView: View { var body: some View { Text("a") } }\n' > a.swift
printf 'import SwiftUI\nstruct BView: View { var body: some View { AView() } }\n' > b.swift
mac="--target macos --minos 15.0 --sdk 27.0 -sdk $sdk --sdk-table $table --sdk-image $image --module-name L -parse-as-library"
phone="--target ios-simulator --minos 26.0 --sdk 27.3 --sdk-table $table --module-name L"
checks=0 faults=0
# expect <error|fine> <file that must be there, or -> <file that must not be there, or -> <arguments of the compiler...>
expect() {
    local want=$1 there=$2 gone=$3 status got=fine
    shift 3
    rm -f out.*
    perl -e 'alarm 60; exec @ARGV' "$compiler" "$@" > said.txt 2>&1 < /dev/null
    status=$?
    [ $status = 0 ] || got=error
    [ $status -le 1 ] || got="exit $status"
    [ "$got" = error ] && ! grep -q 'error: ' said.txt && got="failure without a word"
    [ "$there" = - ] || [ -s "$there" ] || got="$got, no $there"
    [ "$gone" = - ] || [ ! -e "$gone" ] || got="$got, and $gone is there"
    checks=$((checks + 1))
    [ "$got" = "$want" ] && return
    faults=$((faults + 1))
    echo "FAULT: wanted $want, got $got: ${*//$work\//}" | sed "s|$mac|<mac>|; s|$phone|<phone>|"
    head -2 said.txt
}
printf 'right.swift\tout.1.o\nwrong.swift\tout.2.o\n' > mixed.tsv
printf 'right.swift\tout.1.o\n' > right.tsv
for decides in ${turned:+""} "--one=only $all" "--one-open=all"; do
    for mode in "" "-swift-version 6"; do
        expect fine - - -typecheck right.swift $mac $mode $decides
        expect error - - -typecheck wrong.swift $mac $mode $decides
        expect error - - -typecheck right.swift wrong.swift $mac $mode $decides
        expect error - - -typecheck wrong.swift right.swift $mac $mode $decides
        expect fine - - -typecheck right.swift stored.swift $mac $mode $decides
        expect fine out.h - -typecheck -emit-objc-header-path out.h right.swift stored.swift $mac $mode $decides
        expect fine out.o - -c right.swift -o out.o $mac $mode $decides
        expect error - out.o -c wrong.swift -o out.o $mac $mode $decides
        expect error - out.o -c mixed.swift -o out.o $mac $mode $decides
        # Right, but the older checker says that Small is no Holder. It is not asked.
        expect fine out.o - -c stored.swift -o out.o $mac $mode $decides
        expect error - out.h -emit-objc-header-path out.h wrong.swift $mac $mode $decides
        expect error - out.h -typecheck -emit-objc-header-path out.h wrong.swift $mac $mode $decides
        expect fine out.rmi - -c right.swift -o out.o --emit-module-image out.rmi $mac $mode $decides
    done
    # The older front end writes the module, and knows mode 6 only.
    expect fine out.rapidmod - --emit-rapidmod out.rapidmod right.swift $mac -swift-version 6 $decides
    expect error - out.rapidmod --emit-rapidmod out.rapidmod right.swift $mac $decides
    expect error - out.rapidmod --emit-rapidmod out.rapidmod wrong.swift $mac -swift-version 6 $decides
    expect error - out.symbols.json -emit-symbol-graph-path out.symbols.json wrong.swift $mac -swift-version 6 $decides
    # A batch leaves the refused file out, but not without an error if it was to tell others about the module.
    expect fine out.1.o out.2.o --batch mixed.tsv $mac -swift-version 6 $decides
    expect error out.1.o out.rapidmod --batch mixed.tsv --emit-rapidmod out.rapidmod $mac -swift-version 6 $decides
    expect fine out.rapidmod - --batch right.tsv --emit-rapidmod out.rapidmod $mac -swift-version 6 $decides
    expect error - out.o -c a.swift b.swift -o out.o $phone -swift-version 6 $decides
done
# A module image describes all the files, including ones whose declarations are valid but whose bodies fail.
echo 'import L; public func use() -> Int { twice(9) }' > client.swift
echo 'import Client; public func again() -> Int { use() }' > third.swift
echo '--emit-module-image out.rmi' > image.args
printf 'right.swift\t/dev/null\nwrong.swift\t/dev/null\n' > survey.tsv
printf 'client.swift\t/dev/null\n' > survey-client.tsv
printf 'client.swift\tout.o\n' > client.tsv
for version in 5 6; do
    flags="$mac -swift-version $version --one=only $all"
    expect fine out.rmi - -typecheck right.swift --emit-module-image out.rmi $flags
    TMPDIR="$work/right.swift" expect error - out.rmi -typecheck right.swift --emit-module-image out.rmi $flags
    expect error - out.rmi -c wrong.swift -o out.o --emit-module-image out.rmi $flags
    expect error - out.rmi -typecheck wrong.swift --emit-module-image out.rmi $flags
    rm -f invalid.rmi
    expect error out.1.o invalid.rmi --batch mixed.tsv --emit-module-image invalid.rmi -j 2 $flags
    expect error - out.o -c client.swift -o out.o $flags --module-name Client --module-image invalid.rmi
    expect fine out.rmi - --batch right.tsv @image.args -enable-deterministic-check $flags
    cp out.rmi saved.rmi && cp saved.rmi before.rmi || exit 1
    inode=$(stat -f %i saved.rmi)
    expect fine saved.rmi - --batch right.tsv --emit-module-image saved.rmi $flags
    [ "$inode" = "$(stat -f %i saved.rmi)" ] || { faults=$((faults + 1)); echo "FAULT: rewrote unchanged image"; }
    expect error out.1.o out.2.o --batch mixed.tsv --emit-module-image saved.rmi -j 1 $flags
    cmp -s before.rmi saved.rmi || { faults=$((faults + 1)); echo "FAULT: failed batch replaced an existing image"; }
    expect error - out.o -c wrong.swift -o out.o --emit-module-image saved.rmi $flags
    cmp -s before.rmi saved.rmi || { faults=$((faults + 1)); echo "FAULT: failed file replaced an existing image"; }
    expect fine out.o - -c client.swift -o out.o $flags --module-name Client --module-image saved.rmi
    # The older checker cannot check this body, but it is valid for the path that writes the image.
    expect fine out.rmi - -c stored.swift -o out.o --emit-module-image out.rmi $flags
    expect error - out.rmi -c right.swift -o out.o --emit-module-image out.rmi --one-report=out.rmi $flags
    # Surveys can inspect the client after a refusal, but neither end may give a build an object or a public image.
    survey="$flags --one-report=out.report"
    rm -f partial.rmi client.rmi
    expect error partial.rmi - --batch survey.tsv --survey-module-image partial.rmi $survey
    expect error - out.o -c client.swift -o out.o $flags --module-name Client --module-image partial.rmi
    grep -q 'survey only' said.txt || { faults=$((faults + 1)); echo "FAULT: missing survey diagnostic"; }
    expect error - out.rmi --batch client.tsv --emit-module-image out.rmi $flags --module-name Client --module-image partial.rmi
    [ ! -e out.o ] || { faults=$((faults + 1)); echo "FAULT: imported survey into a batch"; }
    expect fine client.rmi - --batch survey-client.tsv --survey-module-image client.rmi $survey --module-name Client --module-image partial.rmi
    grep -q $'^0\tfile\tchecked\t' out.report || { faults=$((faults + 1)); echo "FAULT: no checked file in survey"; }
    expect error - out.o -c third.swift -o out.o $flags --module-name Third --module-image client.rmi
    grep -q 'survey only' said.txt || { faults=$((faults + 1)); echo "FAULT: transitive survey reached a build"; }
    expect error - out.rmi --batch right.tsv --survey-module-image out.rmi $survey
    expect error - out.rmi --batch survey.tsv --survey-module-image out.rmi $flags
    expect error - out.rmi --batch survey.tsv --survey-module-image out.rmi --emit-module-image out.image $survey
    expect error - out.rmi --batch survey.tsv --emit-module-image out.rmi --survey-module-image out.image $survey
    expect error - out.rmi --batch survey.tsv --survey-module-image out.rmi -emit-objc-header-path out.h $survey
done
expect error - out.rmi -c right.swift -o out.o --emit-module-image out.rmi $mac -swift-version 6 --one=shadow --one-report=out.log
expect error - out.o -c right.swift -o out.o --module-image saved.rmi $mac -swift-version 6 --one=off
# What is still closed is refused, not taken in silence.
[ -z "$turned" ] || for level in -O -Osize; do expect error - out.o -c right.swift -o out.o $mac -swift-version 6 $level; done
# The flag admits ordinary code. A dependency still needs a proof before a file can be written.
echo '@_lifetime(borrow x) func f<T: ~Escapable>(_ x: borrowing T) -> T { copy x }' > dependent.swift
echo 'func f<T: ~Escapable>(_ x: borrowing T) -> T { copy x }' > inferred.swift
echo '@_lifetime(borrow missing) func f(_ x: Int) -> Int { x }' > missing.swift
for mode in 5 6; do
    lifetime="$mac --one=only $all -swift-version $mode -enable-experimental-feature Lifetimes"
    expect fine out.o - -c right.swift -o out.o $lifetime
    for f in dependent inferred missing; do
        expect error - out.o -c "$f.swift" -o out.o $lifetime
        grep -q 'unsupported, ownership' said.txt || { faults=$((faults + 1)); echo "FAULT: $f lifetime was not checked"; }
    done
done
printf 'import Builtin\nfunc word(_ x: Builtin.Word) -> Builtin.Word { x }\n' > word.swift
printf 'import Builtin\ntypealias Missing = Builtin.NoSuchType\n' > unknown.swift
printf 'import Builtin\nfunc add(_ x: Builtin.Int64) -> Builtin.Int64 { Builtin.add_Int64(x, x) }\n' > intrinsic.swift
printf 'func add(_ x: Int64) -> Int64 { Int64(Builtin.add_Int64(x._value, x._value)) }\n' > intrinsic_no_import.swift
for mode in 5 6; do
    feature="$mac --one=only $all -swift-version $mode"
    expect fine out.o - -c word.swift -o out.o $feature -enable-experimental-feature BuiltinModule
    expect error - out.o -c word.swift -o out.o $feature -enable-experimental-feature BuiltinModule -disable-experimental-feature BuiltinModule
    expect error - out.o -c unknown.swift -o out.o $feature -enable-experimental-feature BuiltinModule
    expect fine out.o - -c intrinsic.swift -o out.o $feature -enable-experimental-feature BuiltinModule
    expect error - out.o -c intrinsic.swift -o out.o $feature -enable-experimental-feature BuiltinModule -disable-experimental-feature BuiltinModule
    expect error - out.o -c intrinsic_no_import.swift -o out.o $feature -enable-experimental-feature BuiltinModule
    expect error - out.o -c right.swift -o out.o $feature -enable-experimental-feature ManualOwnership
done
# A name that no capability has opens nothing, and the older path must not hide that.
expect error - out.o -c right.swift -o out.o $mac -swift-version 6 --one-open=bases
# The older path compiles only where it is named, and it has no mode 5.
expect fine out.o - -c right.swift -o out.o $mac -swift-version 6 --one=off
expect error - out.o -c right.swift -o out.o $mac -swift-version 5 --one=off
# The image of the SDK lies in the folder sdk beside the compiler, or it is named. Without one there is no object.
plain="${mac/--sdk-image $image /} $all"
mkdir -p tool/compiler tool/sdk && cp "$compiler" tool/compiler/rapidc
mine=$compiler compiler=$work/tool/compiler/rapidc
expect error - out.o -c right.swift -o out.o $plain
grep -q 'no SDK image' said.txt || { faults=$((faults + 1)); echo "FAULT: not said that the image is missing"; }
ln -s "$image" "tool/sdk/$(sed -n "s/.*put '\([^']*\)'.*/\1/p" said.txt)"
expect fine out.o - -c right.swift -o out.o $plain
expect error - out.o -c wrong.swift -o out.o $plain
compiler=$mine
# Only the new path writes an image, so without it there must not be silence.
expect error - out.rmi -c right.swift -o out.o --emit-module-image out.rmi $mac -swift-version 6 --one=off
# Another value with the name self: stock wants the base of a member to be written, and has no super there.
while IFS='|' read -r modes body; do
    printf 'final class Box {\n    var n = 1\n    func f(_ o: Box, _ m: Box?) -> () -> Int { %s }\n}\n' "$body" > hidden.swift
    for mode in $modes; do expect error - out.o -c hidden.swift -o out.o $mac -swift-version $mode --one=only --one-open=all; done
done <<'S'
6|{ [self = o] in n * 10 + self.n }
6|{ if let self = m { return n * 10 + self.n }; return 0 }
6|{ var t = 0; for `self` in [o] { t += n * 10 + self.n }; return t }
6 5|{ [weak o] in guard let self = o else { return 0 }; return n * 10 + self.n }
5|{ [weak self] in guard let self else { return 0 }; let g = { [self] in n * 10 + self.n }; return g() }
S
cat > super.swift <<'S'
class Base { func g() -> Int { 1 } }
final class Next: Base { var k = 2; func f() -> () -> Int { { [weak self] in guard let self else { return 0 }; return super.g() + self.k } } }
S
expect error - out.o -c super.swift -o out.o $mac -swift-version 6 --one=only --one-open=all
# A setter that another file does not see, of a global, by its name or in front of it, in a tuple and as inout.
cat > owner.swift <<'S'
struct Parts { var x = 1; var list = [1] }
nonisolated(unsafe) private(set) var total = 0
nonisolated(unsafe) fileprivate(set) var parts: Parts? = Parts()
enum Memory { nonisolated(unsafe) static private(set) var last = 1 }
func bump(_ n: inout Int) {}
func own() { total += 1; bump(&total); L.total = 2; parts?.x = 1; (total, parts) = (1, nil) }
S
printf 'other.swift\tout.1.o\nowner.swift\tout.2.o\n' > setters.tsv
batch="--batch setters.tsv $mac --one=only --one-open=all -swift-version"
echo 'func f() -> Int { var n = total; bump(&n); var p = parts; p?.x = n; return n + Memory.last }' > other.swift
for mode in 5 6; do expect fine out.1.o - $batch $mode; done
while read -r body; do
    echo "func f() { var n = 1; $body; _ = n; n = 2 }" > other.swift
    for mode in 5 6; do expect fine out.2.o out.1.o $batch $mode; done
done <<'S'
total += 1
L.total = 1
bump(&total)
parts?.x = 1
parts!.list[0] = 1
(n, total) = (1, 2)
(n, Memory.last) = (1, 2)
S
echo "ONLY checks=$checks faults=$faults"
[ $faults = 0 ]
