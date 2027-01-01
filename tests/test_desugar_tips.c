/* Tests of the macros of tips. The reference compiler expands the same programs and prints the expansions
 * (-dump-macro-expansions); both sets have to be equal. Then a program that dumps the values of its rules runs before
 * and after the pass and has to print the same. */

#include "desugar_macro_fixtures.h"
#include "macro_expand.h"

/* What the rules below are about. Each stands in a statement of its own in the last function. */
static const char k_head[] =
    "import TipKit\n"
    "enum Kind: Codable, Sendable { case a }\n"
    "struct Info: Codable, Sendable {\n"
    "  var n = 1; var s = \"a\"; var o: Int? = nil; var l = [1]; var d = [\"a\": 1]; var b = true; var inner: [Info] = []\n"
    "  var donations = [1]; var f = 1.5; var ob: Bool? = nil; var d2 = [\"a\": true]; var e = Kind.a; var `in` = 1\n"
    "  var r: Tips.DonationTimeRange = .week\n"
    "  func f(_ c: () -> Int) -> Tips.DonationTimeRange { .week }\n"
    "  func g(_ x: Int) -> Int { x }\n"
    "  func h(_ x: Tips.DonationTimeRange) -> Tips.DonationTimeRange { x }\n"
    "}\n"
    "let glob = 3\n"
    "@available(macOS 26, *) struct Ns { static let did = Tips.Event(id: \"x\") }\n"
    "@available(macOS 26, *) struct Gn<T> { static var did: Tips.Event<Info> { Tips.Event<Info>(id: \"z\") } }\n"
    "@available(macOS 26, *) let ge = T1.did\n"
    "@available(macOS 26, *) let gp = T1.$c\n"
    "@available(macOS 26, *) struct T1: Tip {\n"
    "  @Parameter static var a: Bool = false\n"
    "  @Parameter static var c: Int = 3\n"
    "  @Parameter static var i: Info = Info()\n"
    "  @Parameter static var o: Int? = nil\n"
    "  @Parameter static var s: String = \"\"\n"
    "  static let did = Event(id: \"did\")\n"
    "  static let don = Tips.Event<Info>(id: \"don\")\n"
    "  static var pc: Tips.Parameter<Info> { $i }\n"
    "  static let rng = Tips.DonationTimeRange.week\n"
    "  let ev = Tips.Event<Info>(id: \"ev\")\n"
    "  var title: Text { Text(\"x\") }\n"
    "  func rules(_ k: Int, _ w: Date, _ r: Tips.DonationTimeRange, _ kk: Info, _ `in`: Int) {\n";
static const char k_tail[] = "  }\n}\n";

/* Uses of `#Rule`, without the name, that become what the reference compiler makes of them. */
static const char *const k_rules[] = {
    "(Self.$c) { $0 != 1 }",
    "(Self.$c) { $0 < 1 }",
    "(Self.$c) { $0 <= 1 }",
    "(Self.$c) { !($0 > k) }",
    "(Self.$c) { ($0 > 1) || $0 == 2 && $0 < 3 }",
    "(Self.$c) { $0 + 1 == 2 }",
    "(Self.$c) { $0 - 1 == 2 * $0 }",
    "(Self.$c) { $0 / 1 == 2 % $0 }",
    "(Self.$c) { -$0 == -2 }",
    "(Self.$c) { $0 > 1 ? true : false }",
    "(Self.$c) { (1...3).contains($0) }",
    "(Self.$c) { (1..<3).contains($0) }",
    "(Self.$c) { [1, 2].contains($0) }",
    "(Self.$c) { x in x == 1 }",
    "(Self.$c) { (x) in x == 1 }",
    "(Self.$c) { (x: Int) in x == 1 }",
    "(Self.$c) { (x: Int) -> Bool in x == 1 }",
    "(Self.$c) { x -> Bool in return x == 1 }",
    "(Self.$c) { return $0 == 1 }",
    "(Self.$o) { $0 == nil }",
    "(Self.$o) { $0! == 1 }",
    "(Self.$o) { ($0 ?? 0) == 1 }",
    "(Self.$i) { $0.o == nil }",
    "(Self.$i) { $0.o ?? 1 == 2 }",
    "(Self.$i) { $0.l.contains(1) }",
    "(Self.$i) { $0.l.isEmpty }",
    "(Self.$i) { $0.l[0] == 1 }",
    "(Self.$i) { $0.d[\"a\"] == 1 }",
    "(Self.$i) { $0.d[\"a\", default: 0] == 1 }",
    "(Self.$i) { $0.l.allSatisfy { $0 > 1 } }",
    "(Self.$i) { $0.l.filter { $0 > 1 }.count == 1 }",
    "(Self.$i) { $0.inner.filter { $0.n > 1 }.isEmpty }",
    "(Self.$i) { $0.inner.contains(where: { $0.n > 1 }) }",
    "(Self.$i) { $0.inner.contains { x in x.n > 1 } }",
    "(Self.$s) { $0.contains(\"a\") }",
    "(Self.$s) { $0.starts(with: \"a\") }",
    "(Self.$s) { $0.localizedStandardContains(\"a\") }",
    "(Self.$s) { $0 == \"a\\(k)\" }",
    "(Self.$i) { $0.l.max()! > 1 }",
    "(Self.$i) { $0.b }",
    "(Self.$i) { !$0.b }",
    "(Self.$i) { $0.o.flatMap { $0 > 1 } ?? false }",
    "(Self.$c) { if $0 == 1 { true } else { false } }",
    "(Self.$i) { if let x = $0.o { x == 1 } else { false } }",
    "(Self.$c) { ($0 as Int) == 1 }",
    "(Self.$c) { $0 is Int }",
    "(Self.$c) { ($0 as? Int) == 1 }",
    "(Self.$c) { ($0 as! Int) == 1 }",
    "(Self.$c) { $0 == 1; }",
    "(T1.$c) { $0 /* c */ == 1 }",
    "(T1.$i) { $0.o?.magnitude == 1 }",
    "(Self.did) { $0.donations.count == 0 }",
    "(Self.did) { $0.donations.donatedWithin(.week).count > 3 }",
    "(Self.did) { $0.donations.donatedWithin(.days(2)).count > 3 }",
    "(Self.don) { $0.donations.largestSubset(groupedBy: \\.n).count > 2 }",
    "(Self.don) { $0.donations.smallestSubset(groupedBy: \\.n).count > 2 }",
    "(Self.don) { $0.donations.count > 2 && $0.donations.count < 5 }",
    "(Self.don) { $0.donations.count > 2 || $0.donations.count < 5 }",
    "(Self.$a, Self.did) { $0 && $1.donations.count > 2 }",
    "(Self.$a, Self.did) { a, d in a && d.donations.count > 2 }",
    "(Self.$a, Self.did) { (a, d) in a && d.donations.count > 2 }",
    "(Self.$a, Self.did) { (a: Bool, d: Tips.Event<Tips.EmptyDonation>) -> Bool in a && d.donations.count > 2 }",
    "(Self.$a, Self.did) { $0 || $1.donations.count > 2 }",
    "(Self.$a, Self.$c) { $1 == 2 && $0 }",
    "(Self.$a, Self.$c) { ($0 && $1 == 2) }",
    "(Self.$a, Self.$c) { $0 && $1 == 2 && $1 < 5 }",
    "(Self.$a, Self.$c) { $0 && ($1 == 2 || $1 < 5) }",
    "(Self.$a, Self.$c) { $0 && $1 == 2 || $1 < 5 }",
    "(Self.$a, Self.$c, Self.did) { $0 && $1 == 2 && $2.donations.count == 1 }",
    "(Self.$a, Self.$c, Self.did) { $0 || $1 == 2 || $2.donations.count == 1 }",
    "(Self.$a, Self.$c, Self.did) { $0 || $1 == 2 && $2.donations.count == 1 }",
    "(Self.$a, Self.$c, Self.did) { ($0 || $1 == 2) && $2.donations.count == 1 }",
    "(Self.$a, Self.$c, Self.did) { $0 && ($1 == 2 || $2.donations.count == 1) }",
    "(ge) { $0.donations.count == 1 }",
    "(Self.pc) { $0.donations.count == 1 }",
    "(Self.$i) { $0.donations.count == 1 }",
    "(Self.$i) { $0.donations.isEmpty }",
    "(Self.$i) { $0.b && $0.n == 1 }",
    "(Self.did) { $0.donations.count != 1 }",
    "(Self.did) { $0.donations.count < 1 }",
    "(Self.did) { $0.donations.count <= 1 }",
    "(Self.did) { 1 == $0.donations.count }",
    "(Self.did) { x in x.donations.count > 1 && x.donations.count < 5 }",
    "(Self.did) { (x) in x.donations.count > 1 }",
    "(Self.did) { (x: Tips.Event<Tips.EmptyDonation>) in x.donations.count > 1 }",
    "(Self.did) { (x: Tips.Event<Tips.EmptyDonation>) -> Bool in x.donations.count > 1 }",
    "(Self.did) { x -> Bool in x.donations.count > 1 }",
    "(Self.did) { $0.donations.count > 1; }",
    "(Self.did) { $0.donations.donatedWithin(r).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.weeks(k)).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(Tips.DonationTimeRange.week).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.week).donatedWithin(.day).count > 1 }",
    "(Self.did) { 1 < $0.donations.donatedWithin(.week).count }",
    "(Self.don) { $0.donations.donatedWithin(.week).largestSubset(groupedBy: \\.n).count > 1 }",
    "(Self.don) { $0.donations.largestSubset(groupedBy: \\.n).donatedWithin(.week).count > 1 }",
    "(Self.don) { $0.donations.largestSubset(groupedBy: \\Info.n).count > 1 }",
    "(Self.don) { $0.donations.largestSubset(groupedBy: \\.inner.count).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n == 1 }).count > 1 }",
    "(Ns.did) { $0.donations.count > 1 }",
    "(Self.did) { $0.donations.count > 1_000 }",
    "(Self.did) { $0.donations.count == 0x10 }",
    "(Self.did) { $0.donations.count > 1 || $0.donations.count < 5 && $0.donations.count != 2 }",
    "(Self.did) { $0 .donations .count > 1 }",
    "(Self.did) { $0/*a*/.donations.count /*b*/ > /*c*/ 1 /*d*/ }",
    "(Self.did) { /*a*/ $0.donations.count > 1 }",
    "(Self.$a, Self.$c) { (($0 && $1 == 2)) }",
    "(Self.$a, Self.$c) { (($0 && $1 == 2)) || $1 == 5 }",
    "(Self.$c, Self.$c) { $0 + 1 == 2 && $1 - 1 == 1 }",
    "(Self.$c, Self.$o) { $0 == k && $1 == nil }",
    "(Self.$c, Self.$o) { $0 == k && $1 != nil }",
    "(Self.$c, Self.$o) { $0 == k && $1 ?? 1 == 1 }",
    "(Self.$c, Self.$i) { $0 == k && $1.b }",
    "(Self.$c, Self.$i) { $0 == k && $1.n == 2 }",
    "(Self.$c, Self.$i) { $0 == k && $1.l.isEmpty }",
    "(Self.$c, Self.$i) { $0 == k && $1.l.contains(1) }",
    "(Self.$c, Self.$i) { $0 == k && $1.l.contains { $0 > 1 } }",
    "(Self.$c, Self.$i) { $0 == k && $1.l.contains { x in x > 1 } }",
    "(Self.$c, Self.$i) { $0 == k && $1.l.contains(where: { $0 > 1 }) }",
    "(Self.$c, Self.$i) { $0 == k && $1.l.filter { $0 > 1 }.count == 1 }",
    "(Self.$c, Self.$i) { $0 == k && $1.l[0] == 1 }",
    "(Self.$c, Self.$i) { $0 == k && $1.d[\"a\"] == 1 }",
    "(Self.$c, Self.$i) { $0 == k && $1.o == nil }",
    "(Self.$c, Self.$i) { c, i in c == k && i.l.contains { x in x > 1 } }",
    "(Self.$c, Self.$i) { c, i in c == k && i.l.contains { $0 > 1 } }",
    "(Self.$c, Self.$i) { (c: Int, i: Info) in c == k && i.b }",
    "(Self.$c, Self.$i) { c, i -> Bool in c == k && i.b }",
    "(Self.$c, Self.$i) { c, _ in c == k && c < 9 }",
    "(Self.$c, Self.$s) { $0 == k && $1 == \"a\" }",
    "(Self.$c, Self.$s) { $0 == k && $1 == \"a\\($1)\" }",
    "(Self.$c, Self.$s) { $0 == k && $1 == \"$1\" }",
    "(Self.$c, Self.$s) { $0 == k && $1.contains(\"a\") }",
    "(Self.$c, Self.$s) { $0 == 1 && $0 == 2 || $1 == \"a\" && $1 != \"b\" }",
    "(Self.$c, Self.$s) { $0 == 1 || $0 == 2 && $1 == \"a\" || $1 != \"b\" }",
    "(Self.$c, Self.$s) { $0 == 1 && ($0 == 2 && $1 == \"a\") }",
    "(Self.$c, Self.$s) { ($0 == 1 && $0 == 2) && $1 == \"a\" }",
    "(Self.$c, Self.$s) { ($0 == 1 && $0 == 2) || ($0 == 3 && $1 == \"a\") }",
    "(Self.$c, Self.$s) { $0 == 1 && $1 == \"a\"; }",
    "(Self.$c, Self.$s) { $0 == 1 && ($0 == 2 || $0 == 3) && $1 == \"a\" }",
    "(Self.did, Self.don) { $0.donations.count > 1 && $1.donations.donatedWithin(.week).count > 1 }",
    "(Self.did, Self.don) { $0.donations.count > 1 && $1.donations.largestSubset(groupedBy: \\.n).count > 1 }",
    "(Self.did, Self.don) { $0.donations.count > 1 && $1.donations.filter({ $0.n == 1 }).count > 1 }",
    "(Self.did, Self.don) { a, b in a.donations.count > 1 && b.donations.filter({ $0.n == 1 }).count > 1 }",
    "(Self.did, Self.don) { $0.donations.count > 1 && ($1.donations.count > 1 || $0.donations.count == 0) }",
    "(Self.did, Self.$a) { $0.donations.count > 1 && $1 }",
    "(Self.did, Self.$a) { 1 > $0.donations.count && $1 == true }",
    "(Self.$c, ge) { $0 == 1 && $1.donations.count == 1 }",
    "(Self.$a, Self.$a, Self.$a, Self.$a) { $0 && $1 && $2 && $3 }",
    "(Self.$a, Self.$a, Self.$a, Self.$a) { ($0 || $1) && ($2 || $3) }",
    "(Self.$a, Self.$a, Self.$a, Self.$a) { $0 && ($1 || ($2 && $3)) }",
    "(Self.$a, Self.$a, Self.$a, Self.$a) { $0 && $1 || $2 && $3 }",
    "(Self.$a, Self.$a) { (x, y) in x && y }",
    "(Self.don) { $0.donations.filter({ $0.n != 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n < 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n <= 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n > 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n >= 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ 1 == $0.n }).count > 1 }",
    "(Self.don) { $0.donations.filter({ 1 < $0.n }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.b == true }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.s == \"a\" }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.o == nil }).count > 1 }",
    "(Self.don) { $0.donations.filter({ x in x.n == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ (x) in x.n == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ (x) -> Bool in x.n == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n == 1; }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n == 1 }).filter({ $0.b == true }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n == 1 }).donatedWithin(.week).count > 1 }",
    "(Self.don) { $0.donations.donatedWithin(.week).filter({ $0.n == 1 }).largestSubset(groupedBy: \\.s).count > 1 }",
    "(Self.don) { 1 < $0.donations.filter({ $0.n == 1 }).count }",
    "(Self.don) { e in e.donations.filter({ $0.n == 1 }).count > 1 }",
    "(Self.don) { e in e.donations.filter({ x in x.n == 1 }).count > 1 }",
    "(Self.don) { $0.donations.smallestSubset(groupedBy: \\.n).donatedWithin(.days(1 + k)).count >= 1 }",
    "(Self.don) { $0.donations.largestSubset(groupedBy: \\.n).count > 1 && $0.donations.filter({ $0.n == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n == 1 }).count > 1 || $0.donations.donatedWithin(.week).count > 1 }",
    "(Self.don) { e in e.donations.filter({ $0.n == 1 }).count > 1 || e.donations.count == 0 }",
    "(Self.don) { e in e.donations.count == 1 && (e.donations.count > 1 || e.donations.count == 0) }",
    "(Self.don) { $0.donations.count == 1 && $0.donations.count == 1 && $0.donations.count == 1 }",
    "(Self.$o) { $0 != nil }",
    "(Self.$o) { nil == $0 }",
    "(Self.$o) { x in x == nil }",
    "(Self.$o) { (x: Int?) in x == nil }",
    "(Self.$o) { x -> Bool in return x == nil }",
    "(Self.$o) { return $0 == nil }",
    "(Self.$o) { $0 == nil; }",
    "(Self.$s) { $0.isEmpty }",
    "(Self.$i) { $0.l.min()! == 1 }",
    "(Self.$i) { $0.l.filter({ $0 > 1 }).count == 1 }",
    "(Self.$i) { $0.l.contains(where: { x in x == 1 }) }",
    "(Self.$i) { $0.inner.contains { $0.l.contains { $0 == 1 } } }",
    "(Self.$i) { $0.l.first == 1 }",
    "(Self.$i) { $0.d[\"a\"] == nil }",
    "(Self.$c) { $0 == 1 && $0 != 2 || $0 > 3 }",
    "(Self.$c) { ($0 == 1 && $0 != 2) || $0 > 3 }",
    "(Self.$c) { $0 == glob }",
    "(Self.$c) { $0 == kk.n }",
    "(Self.$c) { $0 == kk.l[0] }",
    "(Self.$c) { [k, 2].contains($0) }",
    "(Self.$c) { $0 == `in` }",
    "(Self.$c) { ($0 + 1) * 2 == 4 }",
    "(Self.$c) { $0 == 1 as Int }",
    "(Self.$i) { (kk.l).contains($0.n) }",
    "(Self.$a) { (!$0) }",
    "(Self.$a) { (($0 == true)) }",
    "(Self.$a) { true && $0 }",
    "(Self.$o) { ($0 == nil) }",
    "(Self.$o) { (x) in return (x == nil) }",
    "(Self.did) { $0.donations.donatedWithin(.days(kk.l.count)).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.days(kk.n)).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(kk.r).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.days(max(1, 2))).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.days(kk.l[0])).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.days(k * 2 - 1)).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.days(-k)).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.days(k > 1 ? 2 : 3)).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(k == 1 ? .week : .day).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(Self.rng).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin((.week)).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(kk.f { 1 }).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.days(kk.o ?? 1)).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.days(kk.o!)).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(.days(kk.g(1))).count > 1 }",
    "(Self.did) { $0.donations.donatedWithin(kk.h(.week)).count > 1 }",
    "(Self.don) { $0.donations.largestSubset(groupedBy: \\.o!.magnitude).count > 1 }",
    "(Self.don) { $0.donations.largestSubset(groupedBy: \\.l[0]).count > 1 }",
    "(Self.don) { $0.donations.largestSubset(groupedBy: \\.self.n).count > 1 }",
    "(Self.don) { $0.donations.filter({ (x: Tips.Event<Info>.Donation) in x.n == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ (x: Tips.Event<Info>.Donation) -> Bool in x.n == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.f == 1.5 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.f == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.s == \"a\\(k)\" }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.s == #\"a\"# }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.o != nil }).count > 1 }",
    "(Self.don) { $0.donations.filter({ nil == $0.o }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.s < \"a\" }).count > 1 }",
    "(Self.don) { $0.donations.filter({ \"a\" > $0.s }).count > 1 }",
    "(Self.don) { $0.donations.filter({ @Sendable x in x.n == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ [k] x in x.n == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.`in` == 1 }).count > 1 }",
    "(Self.don) { $0.donations.filter({ $0.n == 1 },).count > 1 }",
    "(self.ev) { $0.donations.count > 1 }",
    "(ev) { $0.donations.count > 1 }",
    "(te.T1.did) { $0.donations.count > 1 }",
    "(Self.self.did) { $0.donations.count > 1 }",
    "(type(of: self).did) { $0.donations.count > 1 }",
    "(Gn<Int>.did) { $0.donations.count > 1 }",
    "(type(of: self).$c) { $0 == 1 }",
    "(te.T1.$c) { $0 == 1 }",
    "(Self .$c) { $0 == 1 }",
    "(/* x */ Self.$c /* y */) { $0 == 1 }",
    "(Self.$c,) { $0 == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.l.contains { $0 == k } && $1.inner.allSatisfy { $0.l.contains { $0 == 1 } } }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.b == true && $1.n - 1 > 5 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n * 2 + 1 == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && 2 * $1.n + 1 == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && 2 + 3 * $1.n == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && 1 == 2 * $1.n }",
    "(Self.$c, Self.$i) { $0 == 1 && \"a\" == $1.s }",
    "(Self.$c, Self.$i) { $0 == 1 && true == $1.b }",
    "(Self.$c, Self.$o) { $0 == 1 && nil == $1 }",
    "(Self.$c, Self.$i) { $0 == 1 && -1 == $1.n }",
    "(Self.$c, Self.$i) { $0 == 1 && [1] == $1.l }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n == (k + 1) * 2 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n == kk.l[$1.n] }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.s.contains(\"a\") == true }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.s.contains(\"a\") && $1.s.starts(with: \"b\") }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.d[\"a\", default: 1] == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.ob ?? true }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n == kk.o! }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n == -k }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.b == !kk.b }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n == (kk.o ?? 1) }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.d[\"a\"] == 1 && $1.d2[\"a\", default: true] }",
    "(Self.$c, Self.$i) { $0 == 1 && 1 + 2 == $1.n }",
    "(Self.$c, Self.$i) { $0 == 1 && 1.5 < $1.f }",
    "(Self.$c, Self.$i) { $0 == 1 && -1.5 < $1.f }",
    "(Self.$c, Self.$i) { $0 == 1 && \"a\\(k)\" == $1.s }",
    "(Self.$c, Self.$i) { $0 == 1 && [\"a\": 1] == $1.d }",
    "(Self.$c, Self.$i) { $0 == 1 && [k] == $1.l }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.l == [k, 2] }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.l.allSatisfy { $0 > 1 } }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.l.contains { $0 > 1 && $0 < 3 } }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.o.flatMap { $0 > 1 } == true }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.o.flatMap { $0 > 1 } ?? false }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n == ($1.b ? 1 : 2) }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n / 2 == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n % 2 == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.f / 2 > 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.n == 1 as Int }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.inner[0].n == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.inner.filter({ $0.b }).count == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.l.contains($1.n) }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.l.contains { [1, 2].contains($0) } }",
    "(Self.$c, Self.$i) { a, b in 1 == a && b.l.contains(1) && \"x\" != b.s || false == b.b }",
    "(Self.$c, Self.$i) { `a`, b in `a` == 1 && b.b }",
    "(Self.$c, Self.$i) { `in`, b in `in` == 1 && b.b }",
    "(Self.did) { `in` in `in`.donations.count == 1 }",
    "(Self.$i) { $0.ob ?? true }",
    "(Self.$i) { $0.o?.magnitude == 1 && $0.o! == 1 && $0.o ?? 1 == 1 }",
    "(Self.$i) { ($0.o ?? 1) + 2 * $0.n == 1 }",
    "(Self.$i) { ($0.b || !$0.b) && !($0.b && $0.n == 1) }",
    "(Self.$i) { if $0.b { $0.n == 1 } else if $0.n == 2 { true } else { false } }",
    "(Self.$i) { if $0.b, $0.n == 1 { true } else { false } }",
    "(Self.$i) { return if $0.b { $0.n == 1 } else { false } }",
    "(Self.$i) { $0.inner[0].inner[0].n == 1 }",
    "(Self.$i) { $0.inner.filter({ x in x.inner.contains { y in y.n == x.n } }).isEmpty }",
    "(Self.$i) { ($0.l.min() ?? 1) == 1 && ($0.l.max() ?? 2) == 2 }",
    "(Self.$i) { $0.d == [\"a\": 1] }",
    "(Self.$i) { $0.l == [] }",
    "(Self.$i) { $0.d == [:] }",
    "(Self.$i) { ($0.n as Any) is Int }",
    "(Self.$i) { ($0.n as Any as? Int) == 1 }",
    "(Self.$i) { $0.inner.first?.s.contains(\"a\") == true }",
    "(Self.$i) { $0.inner.first?.o?.magnitude == 1 }",
    "(Self.$i) { ($0.f * -1.5) / 2 > $0.f - 1e3 }",
    "(Self.$i) { ($0.n...5).contains(k) && (1..<$0.n).contains(3) }",
    "(Self.$i) { ($0.n == 1 ? $0.s : \"b\") == \"c\" }",
    "(Self.$i) { ($0.b) }",
    "(Self.$i) { ($0.inner).isEmpty }",
    "(Self.$c, Self.$i) { $0 == 1 && 1 - 2 == $1.n }",
    "(Self.$c, Self.$i) { $0 == 1 && 1 * 2 + 3 == $1.n }",
    "(Self.$c, Self.$i) { $0 == 1 && 1 + 2 * $1.n - 1 == 4 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.d[\"a\"] ?? 1 == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.b != false && $1.n >= 1 && 1 <= $1.n }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.l.contains(k) && $1.l.contains(kk.n) }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.l[k] == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.l[$1.n] == 1 }",
    "(Self.$c, Self.$i) { $0 == 1 && 1 / 2 == $1.n }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.d == [:] }",
    "(Self.$c, Self.$s) { $0 == 1 && $1 < \"b\" && \"a\" <= $1 }",
    "(Self.$c, Self.$i) { $0 == 1 && $1.b == $1.b }",
};

/* Uses that are refused, each with a part of the reason. */
static const char *const k_refused_rules[][2] = {
    { "(Self.$c, { $0 == 1 })", "'#Rule' needs an input and a trailing closure" },
    { "(Self.did) { $0.donations.donatedWithin(Tips.DonationTimeRange.week).count > k }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.filter { $0.date > w }.count > 3 }", "a rule of an event has to count its 'donations'" },
    { "(Self.did) { $0.donations.filter { d in d.date < Date.now }.count > 3 }", "a rule of an event has to count its 'donations'" },
    { "(Self.did) { $0.donations.filter({ $0.date < Date() }).count > 3 }", "a filter of donations that is not one comparison of a" },
    { "(Self.did) { $0.donations.filter { Calendar.current.isDateInToday($0.date) }.count > 3 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.filter { $0.n == 1 }.count > 2 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.filter { $0.n >= 1 }.count > 2 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.filter { $0.n == 1 && $0.b }.count > 2 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.filter { $0.n == 1 }.largestSubset(groupedBy: \\.s).count > 2 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.filter { $0.n == 1 }.donatedWithin(.hour).count > 2 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.donatedWithin(.hour).filter { $0.n == 1 }.count > 2 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { !($0.donations.count > 2) }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.don) { $0.donations.contains { $0.n == 1 } }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.don) { $0.donations.allSatisfy { $0.n == 1 } }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.$a, Self.$c) { $0 }", "a rule of several inputs has to combine its conditions with" },
    { "(gp) { $0 == 1 }", "a rule of an event compares something else than" },
    { "(Self.pc) { $0.donations.isEmpty }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.pc) { $0.b }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.pc) { $0.n == 1 }", "a rule of an event compares something else than" },
    { "(Self.pc) { !$0.b }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.pc) { $0.l.contains(1) }", "a rule of an event has to compare its 'donations.count'" },
    { "(gp) { ($0 == 1) }", "a rule of an event has to compare its 'donations.count'" },
    { "(gp) { $0 + 1 == 1 }", "a rule of an event compares something else than" },
    { "(Self.did) { $0.id == \"did\" }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count == k }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count == k + 1 }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count == Self.lim }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count == kk.n }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count == glob }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count == -1 }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count == Int(\"1\")! }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count == max(1, 2) }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count == (1) }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count + 1 == 1 }", "a rule of an event compares something else than" },
    { "(Self.did) { k < $0.donations.count }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { ($0.donations.count > 1) }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { ($0.donations.count) > 1 }", "a rule of an event compares something else than" },
    { "(Self.did) { x in return x.donations.count > 1 }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { return $0.donations.count > 1 }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.donatedWithin(.week).count > k }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.don) { $0.donations.filter { x in x.n == 1 }.count > 1 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.filter { (x) in x.n == 1 }.count > 1 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.filter { $0.s == \"a\" }.count > 1 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.filter { $0.b }.count > 1 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.filter(\\.b).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.first!.n > 1 }", "a rule of an event compares something else than" },
    { "(Self.don) { $0.donations[0].n > 1 }", "a rule of an event compares something else than" },
    { "(Self.don) { $0.donations.count(where: { $0.n == 1 }) > 1 }", "a rule of an event compares something else than" },
    { "(Ns.ev(1)) { $0.donations.count > 1 }", "an input of '#Rule' that is not the name of a parameter or" },
    { "(Tips.Event(id: \"q\")) { $0.donations.count > 1 }", "an input of '#Rule' that is not the name of a parameter or" },
    { "(Self.did) { $0.donations.count > 1 ? true : false }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { if $0.donations.count > 1 { true } else { false } }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count ... 5 ~= 3 }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { (1...3).contains($0.donations.count) }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count > `in` }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.map { $0.date }.count > 1 }", "a rule of an event has to count its 'donations'" },
    { "(Self.did) { $0.donations.count as Int > 1 }", "a rule of an event compares something else than" },
    { "(Self.did) { $0.donations.count is Int }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count > Int(1) }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count > (k) }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.did) { $0.donations.count > 1.magnitude }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.$c, Self.$s) { $0 == 1 ? true : $1 == \"a\" }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$c, Self.$s) { if $0 == 1 { true } else { $1 == \"a\" } }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$a, Self.$a) { x, y in x && y == x }", "a condition of a rule that is about more than one of its" },
    { "(Self.don) { $0.donations.filter({ $0.n == k }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.n == k + 1 }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.n == Self.lim }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.n == kk.n }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.n == -1 }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.n == Int(1) }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.n == (1) }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.b }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ !$0.b }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.inner.count == 1 }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.l == [1] }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.l[0] == 1 }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.n == 1 && $0.b == true }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.date > w }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ x in return x.n == 1 }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ return $0.n == 1 }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ ($0.n == 1) }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.n == $0.n }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.n == 1 }).isEmpty }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.don) { $0.donations.count == 1.0 }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.don) { $0.donations.donatedWithin(.week).isEmpty }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.don) { $0.donations.count.magnitude > 1 }", "a rule of an event compares something else than" },
    { "(Self.don) { $0.id.count > 1 }", "a rule of an event has to count its 'donations'" },
    { "(Self.don) { $0.donations.underestimatedCount > 1 }", "a rule of an event compares something else than" },
    { "(Self.don) { $0.donations.first?.n == 1 }", "a rule of an event compares something else than" },
    { "(Self.$o) { $0 == nil || $0! == 1 }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.$o) { !($0 == nil) }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.$i) { $0.inner.contains { $0.o == nil } }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.$i) { $0.inner.allSatisfy { x in x.o == nil && x.b } }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.$o) { [nil, 1].contains($0) }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.$o) { if let x = $0 { x == 1 } else { $0 == nil } }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.$o) { $0 == nil ? true : false }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.$c) { [k, 2 + 1].contains($0) }", "a collection literal in a predicate, not only of literals" },
    { "(Self.$c) { $0 > 1 == true }", "the order of the operators in a predicate is open" },
    { "(Self.$c) { [k] c in c == k }", "a rule's closure with captures, attributes or effects" },
    { "(Self.$a) { $0 == (true) }", "a literal or name in parentheses in a predicate" },
    { "(Self.$o) { nil == nil }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.$o) { ($0 ?? nil) == nil }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.did) { $0.donations.count == #line }", "'#' inside of a '#Rule'" },
    { "(Self.don) { $0.donations.largestSubset(groupedBy: kpv).count > 1 }", "not supported in a rule of an event: 'largestSubset'" },
    { "(Self.don) { $0.donations.largestSubset(groupedBy: Self.kps).count > 1 }", "not supported in a rule of an event: 'largestSubset'" },
    { "(Self.don) { $0.donations.filter({ $0.e == .a }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ $0.o! == 1 }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { $0.donations.filter({ kk.n == 1 }).count > 1 }", "a filter of donations that is not one comparison of a" },
    { "(Self.don) { [k] x in x.donations.count > 1 }", "a rule's closure with captures, attributes or effects" },
    { "((Self.did)) { $0.donations.count > 1 }", "an input of '#Rule' that is not the name of a parameter or" },
    { "(Self.evs[0]) { $0.donations.count > 1 }", "an input of '#Rule' that is not the name of a parameter or" },
    { "(Self.evs.first!) { $0.donations.count > 1 }", "an input of '#Rule' that is not the name of a parameter or" },
    { "(Self.$c.self) { $0 == 1 }", "a rule of an event compares something else than" },
    { "((Self.$c)) { $0 == 1 }", "an input of '#Rule' that is not the name of a parameter or" },
    { "(Self.$a, Self.$i) { a, _ in a }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$a, Self.$i) { _, _ in true }", "a rule of several inputs has to combine its conditions with" },
    { "<Tips.Parameter<Int>>(Self.$c) { $0 == 1 }", "this form of '#Rule'" },
    { "(Self.$c, Self.$i) { a, b in a == 1 && b.inner.contains { x in x.n == a } }", "a condition of a rule that is about more than one of its" },
    { "(Self.$c, Self.$i) { $0 == 1 && $1.b == (true) }", "a literal or name in parentheses in a predicate" },
    { "(Self.$c, Self.$i) { $0 == 1 && $1.b ? true : false }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$c, Self.$i) { $0 == 1 && $1.n == 1 == true }", "the order of the operators in a predicate is open" },
    { "(Self.$c, Self.$i) { $0 == 1 && $1.inner.filter { $0.o == nil }.count == 1 }", "'nil' in a rule that is more than a comparison with it" },
    { "(Self.$c, Self.$i) { $0 == 1 && $1.s.contains(\"a\\($1.n)\") }", "an interpolation in a rule" },
    { "(Self.$c, Self.$i) { a, b in a == 1 && b.s.contains(\"a\\(b.n)\") }", "an interpolation in a rule" },
    { "(Self.$s) { $0.hasPrefix(\"a\") }", "this call is not supported in a predicate" },
    { "(Self.$s) { $0.caseInsensitiveCompare(\"a\") == .orderedSame }", "this expression is not supported in a predicate" },
    { "(Self.$a, Self.$c) { !$0 && $1 == 2 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$a, Self.$c) { ($0) && ($1 == 2) }", "a condition in parentheses: the rule would leave it out" },
    { "(Self.$a, Self.$c) { $0 == ($1 == 2) }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$a, Self.$c) { return $0 && $1 == 2 }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$a, Self.$c) { true && $0 && $1 == 2 }", "a condition of a rule that does not start with one of its" },
    { "(Self.pc) { $0.b && $0.n == 1 }", "a rule of an event has to compare its 'donations.count'" },
    { "(gp) { $0 == 1 && $0 < 5 }", "a rule of an event compares something else than" },
    { "(Self.did) { true || $0.donations.count > 1 }", "a condition of a rule that does not start with one of its" },
    { "(Self.did) { !($0.donations.count > 1) && $0.donations.count < 5 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$a, Self.$c) { ($0) && $1 == 2 }", "a condition in parentheses: the rule would leave it out" },
    { "(Self.$a, Self.$c) { !$0 || $1 == 5 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$a, Self.$c) { $1 == 5 && !$0 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$a, Self.$c) { $0 == ($1 == 5) }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$c, Self.$c) { $0 == $1 }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$c, Self.$c) { 1 == $0 && k == $1 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$o) { $0 == k && $1! == 1 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$o) { $0 == k && ($1 ?? 1) == 1 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$i) { $0 == k && !$1.b }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$i) { $0 == k && $1.o?.magnitude == 1 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$i) { (c, i) -> Bool in return c == k && i.b }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$c, Self.$s) { $0 == k && [\"a\", \"b\"].contains($1) }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$s) { (1...3).contains($0) && $1 == \"a\" }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$s) { $0 is Int && $1 == \"a\" }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$s) { $0 == 1 && ($1 == \"a\" ? true : false) }", "a condition in parentheses: the rule would leave it out" },
    { "(Self.$c, Self.$s) { $0 == 1 && k == 2 && $1 == \"a\" }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$s) { $0 == 1 && kk.b && $1 == \"a\" }", "a condition of a rule that does not start with one of its" },
    { "(Self.did, Self.don) { $0.donations.count > $1.donations.count }", "a rule of several inputs has to combine its conditions with" },
    { "(gp, ge) { $0 == 1 && $1.donations.count == 1 }", "a rule of an event compares something else than" },
    { "(Self.$a, Self.$a) { $0 != $1 }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.$s) { $0.localizedCaseInsensitiveContains(\"a\") }", "this call is not supported in a predicate" },
    { "(Self.$c) { $0 == Int(1) }", "this call is not supported in a predicate" },
    { "(Self.$c) { $0 == max(1, 2) }", "this call is not supported in a predicate" },
    { "(Self.$c) { $0 & 1 == 1 }", "the operator '&' is not supported in a predicate" },
    { "(Self.$c) { ~$0 == 1 }", "this expression is not supported in a predicate" },
    { "(Self.$c) { +$0 == 1 }", "this expression is not supported in a predicate" },
    { "(Self.$c) { let x = 1; return $0 == x }", "a predicate has to be a single expression" },
    { "(Self.$c) { $0 == Double(\"1\") as? Int }", "this call is not supported in a predicate" },
    { "(Self.$c) { (1, 2) == ($0, 2) }", "this expression is not supported in a predicate" },
    { "(Self.$c, Self.$i) { a, _ in a == 1 }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.did) { a in a.donations.count > 1 && a.donations.count > glob }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.$c, Self.$i) { $0 == 1 && $1.n is Int }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$i) { $0 == 1 && $1.l.min()! > 1 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$i) { $0 == 1 && kk.n == $1.n }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$i) { $0 == 1 && -$1.n == 1 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$i) { $0 == 1 && ($1.d[\"a\", default: 1] == 1 || ($1.b)) }", "a condition in parentheses: the rule would leave it out" },
    { "(Self.$i) { $0.n ... 5 ~= 3 }", "the operator '~=' is not supported in a predicate" },
    { "(Self.$i) { switch $0.n { case 1: true; default: false } }", "a predicate has to be a single expression" },
    { "(Self.$i) { ($0.b, true).0 }", "this expression is not supported in a predicate" },
    { "(Self.$c) { ($0) == (1) }", "a literal or name in parentheses in a predicate" },
    { "(Self.did) { $0.donations.isEmpty }", "a rule of an event has to compare its 'donations.count'" },
    { "(Self.$a, Self.$c) { !($0 && $1 == 2) }", "a rule of several inputs has to combine its conditions with" },
    { "(Self.did) { ($0.donations.count > 1) && $0.donations.count < 5 }", "a condition in parentheses: the rule would leave it out" },
    { "(Self.$a, Self.$c) { $0 && ($1 == 2) }", "a condition in parentheses: the rule would leave it out" },
    { "(Self.$a, Self.$c) { $0 == true && ($1 == 2) }", "a condition in parentheses: the rule would leave it out" },
    { "(Self.$a, Self.$c) { ($0 == true) && $1 == 2 }", "a condition in parentheses: the rule would leave it out" },
    { "(Self.$c, Self.$c) { $0 > $1 && $1 == 1 }", "a condition of a rule that is about more than one of its" },
    { "(Self.$c, Self.$i) { c, i in c == k && i.l.contains { c in c > 1 } }", "a condition of a rule that is about more than one of its" },
    { "(Self.$c, Self.$s) { $0 == k && $1 == \"a\\($0)\" }", "a condition of a rule that is about more than one of its" },
    { "(Self.did, Self.don) { $0.donations.count > 1 && ($1.donations.count > 1) }", "a condition in parentheses: the rule would leave it out" },
    { "(Self.$a, Self.$a) { $0 && $1 == $0 }", "a condition of a rule that is about more than one of its" },
    { "(Self.$c) { @Sendable c in c == 1 }", "a rule's closure with captures, attributes or effects" },
    { "(Self.$a) { ($0) }", "a literal or name in parentheses in a predicate" },
    { "(Self.$c) { $0 == #line }", "'#' inside of a '#Rule'" },
    { "(Self.$s) { $0 == #function }", "'#' inside of a '#Rule'" },
    { "(Self.don) { @Sendable x in x.donations.count > 1 }", "a rule's closure with captures, attributes or effects" },
    { "(Self.don) { @Sendable x in x.donations.count > 1 && x.donations.count < 6 }", "a rule's closure with captures, attributes or effects" },
    { "(Self.don) { [k] x in x.donations.count > 1 && x.donations.count < 6 }", "a rule's closure with captures, attributes or effects" },
    { "(Self.$i) { ($0).b }", "a literal or name in parentheses in a predicate" },
    { "(Self.$c, Self.$i) { $0 == 1 && [$1.n] == $1.l }", "a collection literal in a predicate, not only of literals" },
    { "(Self.$c, Self.$i) { $0 == 1 && \"a\\($1.n)\" == $1.s }", "an interpolation in a rule" },
    { "(Self.$c, Self.$i) { $0 == 1 && [\"a\": $1.n] == $1.d }", "a collection literal in a predicate, not only of literals" },
    { "(Self.$c, Self.$i) { $0 == 1 && $1.l == [$1.n] }", "a collection literal in a predicate, not only of literals" },
    { "(Self.$c, Self.$i) { $0 == 1 && 1 + k == $1.n }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$s) { $0 == 1 && \"a\" == \"a\\($1)\" }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$s) { $0 == 1 && 1...3 ~= $0 }", "a condition of a rule that does not start with one of its" },
    { "(Self.$c, Self.$i) { $0 == 1 && $1.inner.first?.n == 1 }", "a condition of a rule that does not start with one of its" },
    { "(Self.don) { $0.donations.filter({ $0.s == \"a\\($0.n)\" }).count > 1 }", "a donation inside of the literal it is compared with" },
    { "(Self.$i) { $0.s == \"a\\($0.n)\" }", "an interpolation in a rule" },
    { "(Self.$s) { $0 == \"a\\(kk.n)\" }", "an interpolation in a rule" },
};

/* Whole programs with `@Parameter`. */
static const struct Case {
    const char *name, *src;
    const char *refuse;     /* a part of the reason, if it has to be refused; it is not compared then */
} k_cases[] = {
    { "refused: two access levels",
      "import TipKit\n"
      "public struct T: Tip {\n"
      "  @Parameter public private(set) static var no: Int = 1\n"
      "  public var title: Text { Text(\"x\") }\n"
      "}\n", "no more than an access level" },
    { "parameters: access, attributes, types and values",
      "import TipKit\n"
      "struct Info: Codable, Sendable { var n = 1 }\n"
      "public struct T: Tip {\n"
      "  @Parameter private(set) static var a: Int = 1\n"
      "  @Parameter package static var b: Int = 1; @Parameter fileprivate static var c: Int = 1\n"
      "  @Parameter internal static var d: Int = 1\n"
      "  @Parameter static public var e: Int = 1\n"
      "  @Parameter internal(set) static var f: Bool = false\n"
      "  @MainActor @Parameter static var g: Int = 1\n"
      "  @available(macOS 15, *) @Parameter static var h: Int = 1\n"
      "  /// about i\n"
      "  @Parameter\n"
      "  static var i: Int = 1\n"
      "  @Parameter static var j: Optional<Int> = 1\n"
      "  @Parameter static var k: Info = Info(n: /* c */ 2)\n"
      "  @Parameter static var l: [String: [Int]] = [\n"
      "    \"a\": [1, 2], // one\n"
      "    \"b\": [3]\n"
      "  ]\n"
      "  @Parameter(.transient, .transient) static var m: Int = 1\n"
      "  @Parameter(Tips.ParameterOption.transient) static var n: Int = 1\n"
      "  @Parameter(\n"
      "    .transient\n"
      "  ) static var o: Int = 1\n"
      "  @TipKit.Parameter static var p: Int = 1\n"
      "  @Parameter() static var q: (Int) = (1)\n"
      "  @Parameter static var r: Int = { 3 }()\n"
      "  @Parameter static var s: Int = 1 + 2\n"
      "  @Parameter static var t: Int = Self.y ? 1 : 2\n"
      "  static let y = true\n"
      "  @Parameter static var u: Bool = // c\n"
      "     false\n"
      "  @Parameter static var v: Int = 1 // c\n"
      "     + 2\n"
      "  @Parameter static var w: Int?=nil /* w */\n"
      "  @Parameter static var x: String = \"a // b\"\n"
      "  // about z\n"
      "  @Parameter static var z: String = \"a\\(1)\"; var after: Int { Self.i }\n"
      "  public var title: Text { Text(\"x\") }\n"
      "}\n", NULL },
    { "parameters: owners",
      "import TipKit\n"
      "enum E { @Parameter static var a: Bool = false }\n"
      "extension E { @Parameter static var b: Bool = false }\n"
      "struct O { struct In { @Parameter static var c: Bool = false } }\n"
      "@MainActor struct M { @Parameter static var d: Bool = false }\n"
      "extension O.In { @Parameter static var e: Bool = false }\n", NULL },
    { "refused: no type", "import TipKit\nstruct T { @Parameter static var a = false }\n", "needs a type and an initial value" },
    { "refused: no value", "import TipKit\nstruct T { @Parameter static var a: Bool }\n", "needs a type and an initial value" },
    { "refused: implicitly unwrapped", "import TipKit\nstruct T { @Parameter static var a: Int! = 1 }\n", "needs a type and an initial value" },
    { "refused: backticks", "import TipKit\nstruct T { @Parameter static var `in`: Int = 1 }\n", "backticks" },
    { "refused: a space before the colon", "import TipKit\nstruct T { @Parameter static var a : Int = 1 }\n", "between it and the colon" },
    { "refused: a comment before the colon", "import TipKit\nstruct T { @Parameter static var a/* */: Int = 1 }\n", "between it and the colon" },
    { "refused: a comment behind", "import TipKit\nstruct T { @Parameter static var a: Int = 1 // one\n}\n", "a comment behind" },
    { "refused: two comments behind", "import TipKit\nstruct T { @Parameter static var a: Int = 1 /* o */ // one\n}\n", "a comment behind" },
    { "refused: line", "import TipKit\nstruct T { @Parameter static var a: Int = #line }\n", "'#' in the initial value" },
    { "refused: function", "import TipKit\nstruct T { @Parameter static var a: String = f(\n#function) }\n", "'#' in the initial value" },
    { "refused: let", "import TipKit\nstruct T { @Parameter static let a: Int = 1 }\n", "one variable without accessors" },
    { "refused: computed", "import TipKit\nstruct T { @Parameter static var a: Int { 1 } }\n", "one variable without accessors" },
    { "refused: observer", "import TipKit\nstruct T { @Parameter static var a: Int = 1 { didSet { } } }\n", "one variable without accessors" },
    { "refused: two variables", "import TipKit\nstruct T { @Parameter static var a: Int = 1, b: Int = 2 }\n", "one variable without accessors" },
    { "refused: a tuple", "import TipKit\nstruct T { @Parameter static var (a, b): (Int, Int) = (1, 2) }\n", "one variable without accessors" },
    { "refused: not static", "import TipKit\nstruct T { @Parameter var a: Int = 1 }\n", "a static property" },
    { "refused: nonisolated", "import TipKit\nstruct T { @Parameter nonisolated static var a: Int = 1 }\n", "a static property" },
    { "refused: class", "import TipKit\nfinal class T { @Parameter static var a: Int = 1 }\n", "in a class" },
    { "refused: actor", "import TipKit\nactor T { @Parameter static var a: Int = 1 }\n", "in a class" },
    { "refused: extension of a class", "import TipKit\nfinal class T { }\nextension T { @Parameter static var a: Int = 1 }\n", "in a class" },
    { "refused: extension of a generic type", "import TipKit\nstruct T<U> { }\nextension T { @Parameter static var a: Int = 1 }\n", "in a generic type" },
    { "refused: extension of a protocol", "import TipKit\nprotocol T { }\nextension T { @Parameter static var a: Int = 1 }\n", "in a protocol" },
    { "refused: extension of an unknown type", "import TipKit\nextension Text { @Parameter static var a: Int = 1 }\n", "not known" },
    { "refused: generic", "import TipKit\nstruct T<U> { struct V { @Parameter static var a: Int = 1 } }\n", "in a generic type" },
    { "refused: global", "import TipKit\n@Parameter var a: Int = 1\n", "" },
    { "refused: local", "import TipKit\nfunc f() { @Parameter var a: Int = 1 }\n", "" },
    { "refused: options", "import TipKit\nstruct T { @Parameter(g(1)) static var a: Int = 1 }\n", "more than a name" },
};

/* Dumps what the rules hold. */
static const char k_program[] =
    "import TipKit\n"
    "struct Info: Codable, Sendable { var n = 1; var s = \"a\"; var o: Int? = nil; var l = [1]; var b = true }\n"
    "struct T: Tip {\n"
    "  @Parameter static var on: Bool = false\n"
    "  @Parameter(.transient) static var count: Int = 3\n"
    "  @Parameter static var info: Info = Info()\n"
    "  static let did = Event(id: \"did\")\n"
    "  static let don = Tips.Event<Info>(id: \"don\")\n"
    "  var title: Text { Text(\"x\") }\n"
    "  var rules: [Rule] {\n"
    "    #Rule(Self.$on) { $0 }\n"
    "    #Rule(Self.$count) { $0 > 1 && $0 != 7 }\n"
    "    #Rule(Self.$info) { $0.o == nil }\n"
    "    #Rule(Self.$info) { nil != $0.o }\n"
    "    #Rule(Self.$info) { $0.l.contains { $0 == 2 } || ($0.o ?? 1) == $0.n }\n"
    "    #Rule(Self.did) { $0.donations.count > 2 }\n"
    "    #Rule(Self.did) { 3 <= $0.donations.donatedWithin(.week).count }\n"
    "    #Rule(Self.don) { $0.donations.filter({ $0.n == 1 }).smallestSubset(groupedBy: \\.s).count == 4 }\n"
    "    #Rule(Self.$on, Self.$count) { $0 && $1 == 2 }\n"
    "    #Rule(Self.$on, Self.$info, Self.did) { a, b, c in (a || b.o == nil) && 2 < c.donations.count && b.b }\n"
    "  }\n"
    "}\n"
    "func show(_ x: Any, _ name: String, _ depth: Int) {\n"
    "  let m = Mirror(reflecting: x)\n"
    "  var value = \"\"\n"
    "  if let d = x as? Data {\n"
    "    let json = try? JSONSerialization.jsonObject(with: d, options: .fragmentsAllowed)\n"
    "    let sorted = json.flatMap { try? JSONSerialization.data(withJSONObject: $0, options: [.sortedKeys, .fragmentsAllowed]) }\n"
    "    value = String(decoding: sorted ?? d, as: UTF8.self)\n"
    "  } else if m.children.isEmpty && m.displayStyle != .class { value = \"\\(x)\" }\n"
    "  print(String(repeating: \" \", count: depth) + name, type(of: x), value)\n"
    "  if x is Data || depth > 12 { return }\n"
    "  for c in m.children { show(c.value, c.label ?? \"-\", depth + 1) }\n"
    "  if let s = m.superclassMirror { for c in s.children { show(c.value, c.label ?? \"-\", depth + 1) } }\n"
    "}\n"
    "@main struct Main {\n"
    "  static func main() {\n"
    "    print(T.on, T.count, T.info.n, T.$on.wrappedValue)\n"
    "    T.count = 5; T.info.n = 6; T.on.toggle()\n"
    "    print(T.on, T.count, T.info.n, T.$count.wrappedValue)\n"
    "    for rule in T().rules { show(rule, \"rule\", 0) }\n"
    "  }\n"
    "}\n";

/* Only for directories that this program made with mkdtemp. */
static void ds_remove_dir(const char *dir) {
    const char *argv[] = { "rm", "-rf", dir, NULL };
    ds_run_program(argv, "/dev/null", "/dev/null", 20);
}

static int g_mode; /* language mode of this process: 5 or 6 */
static char g_plugins[1024];

static bool find_toolchain(void) {
    FILE *f = popen("xcrun --show-sdk-platform-path", "r");
    if (!f) return false;
    char line[700] = "";
    const bool ok = fgets(line, sizeof(line), f) != NULL;
    pclose(f);
    line[strcspn(line, "\n")] = '\0';
    snprintf(g_plugins, sizeof(g_plugins), "%s/Developer/usr/lib/swift/host/plugins", line);
    return ok;
}

static bool expand(DsCtx *c, SourceFile *sf, const char *src) {
    MacroConfig cfg;
    MacroExpandResult r;
    macro_config_init_defaults(&cfg);
    cfg.module_name = "te";
    cfg.swift_major = g_mode;
    macro_expand_file(c->arena, sf, &cfg, &r);
    c->swift_major = g_mode;
    c->source = sv_from_cstr(src);
    return ds_test_macros(c, sf);
}

/* ---- What a tree has of the library: rules, properties with `$` and accessors that use them, as text ---- */

typedef struct Found {
    DsCtx *c;
    DsVec texts;
    const char *why;
} Found;

/* `$` in front of a letter, in names that source may not declare, is spelled `dlr_`. */
static char *without_dollars(Arena *a, const char *text, size_t len) {
    char *out = (char *)arena_alloc(a, len * 4 + 1, 1);
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        const char next = i + 1 < len ? text[i + 1] : ' ';
        if (text[i] == '$' && (next | 0x20) >= 'a' && (next | 0x20) <= 'z') {
            memcpy(out + n, "dlr_", 4);
            n += 4;
        } else {
            out[n++] = text[i];
        }
    }
    out[n] = '\0';
    return out;
}

/* Without white space. */
static void keep(Found *f, const char *text) {
    if (!text) return;
    char *out = without_dollars(f->c->arena, text, strlen(text));
    size_t n = 0;
    for (const char *p = out; *p; p++) {
        if (!strchr(" \t\n", *p)) out[n++] = *p;
    }
    out[n] = '\0';
    ds_push(f->c, &f->texts, out);
}

static DsWalk find_rule(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Found *f = (Found *)ctx;
    const AstExpr *e = *slot;
    const AstExpr *callee = e->kind == EXPR_CALL ? e->as.call.callee : NULL;
    if (!callee || callee->kind != EXPR_MEMBER || !sv_eq_cstr(callee->as.member.member.name, "Rule")) return DS_GO;
    const DsPrintOptions o = { .keep_dollar = true };
    keep(f, ds_print_expr(f->c->arena, e, &o, &f->why));
    return DS_SKIP;
}

static DsWalk find_property(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Found *f = (Found *)ctx;
    const AstDecl *d = *slot;
    if (d->kind != DECL_VAR || d->as.var_decl.bindings[0].pattern->kind != PAT_IDENT) return DS_GO;
    const AstPatternBinding *b = &d->as.var_decl.bindings[0];
    const StrView name = b->pattern->as.ident.name;
    const DsPrintOptions o = { .keep_dollar = true };
    if (sv_starts_with_cstr(name, "$") || sv_starts_with_cstr(name, "dlr_")) {
        keep(f, ds_print_decl(f->c->arena, d, &o, &f->why));
        return DS_SKIP;
    }
    if (b->accessor_count != 2) return DS_GO;
    /* The accessors in a property that is always the same */
    AstDecl *own = ds_parse_or_report(f->c->arena, "var q: Int { 1 }\n", "a property")->decls[0];
    own->as.var_decl.bindings[0].accessors = b->accessors;
    own->as.var_decl.bindings[0].accessor_count = 2;
    own->as.var_decl.bindings[0].has_accessor_block = b->has_accessor_block;
    keep(f, ds_print_decl(f->c->arena, own, &o, &f->why));
    return DS_SKIP;
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void collect(Found *f, SourceFile *sf) {
    ds_walk_file(&(DsVisitor){ .ctx = f, .decl = find_property, .expr = find_rule }, sf);
}

/* The expansions in a dump: `@__swiftmacro_...`, a line, the text, a line. */
static bool read_dump(Found *f, const char *dump) {
    static const char k_line[] = "------------------------------\n";
    Arena *a = f->c->arena;
    for (const char *p = dump; (p = strstr(p, "@__swiftmacro_")) != NULL;) {
        const char *text = strstr(p, k_line);
        const char *end = text ? strstr(text + sizeof(k_line) - 1, k_line) : NULL;
        if (!end) return true;
        text += sizeof(k_line) - 1;
        p = end;
        const char *piece = without_dollars(a, text, (size_t)(end - text));
        const char *form = strncmp(piece, "Tips.Rule(", 10) == 0 ? "let x = %s\n" : piece[0] == '{' ? "struct M { static var x: Int %s }\n" : "struct M {\n%s\n}\n";
        const size_t size = strlen(piece) + 80;
        char *src = (char *)arena_alloc(a, size, 1);
        snprintf(src, size, form, piece);
        SourceFile *sf = ds_parse_or_report(a, src, "an expansion of the reference compiler");
        if (!sf) return ds_fail("it is", piece, 12);
        collect(f, sf);
    }
    return true;
}

static bool compile(const char *dir, const char *src, const char *exe, char *out, size_t size) {
    char file[200], err[200];
    snprintf(file, sizeof(file), "%s/te.swift", dir);
    snprintf(out, size, "%s/out", dir);
    snprintf(err, sizeof(err), "%s/err", dir);
    ds_write_all(file, src, strlen(src));
    const char *dump[] = { "swiftc", "-swift-version", g_mode == 5 ? "5" : "6", "-parse-as-library", "-suppress-warnings", "-target",
                           exe ? "arm64-apple-macos26" : "arm64-apple-macos15", "-package-name", "p", "-plugin-path", g_plugins, file, exe ? "-o" : "-typecheck",
                           exe ? exe : "-Xfrontend", exe ? NULL : "-dump-macro-expansions", NULL };
    if (ds_run_program(dump, out, err, 110) == 0) return true;
    DsText o = ds_read_all(out), e = ds_read_all(err);
    const char *error = strstr(e.ptr, " error: ");
    while (error && error > e.ptr && error[-1] != '\n') error--;
    ds_fail("the reference compiler reports an error:", error ? error : e.ptr, 12);
    free(o.ptr);
    free(e.ptr);
    return false;
}

static char *copy_file(Arena *a, const char *path) {
    DsText t = ds_read_all(path);
    char *out = (char *)arena_alloc(a, t.len + 1, 1);
    memcpy(out, t.ptr, t.len + 1);
    free(t.ptr);
    return out;
}

static char *dump_of(Arena *a, const char *src) {
    char dir[] = "/tmp/ds_tips.XXXXXX", out[200], err[200];
    if (!mkdtemp(dir)) return NULL;
    char *all = NULL;
    if (compile(dir, src, NULL, out, sizeof(out))) {
        snprintf(err, sizeof(err), "%s/err", dir);
        const char *o = copy_file(a, out), *e = copy_file(a, err);
        const size_t size = strlen(o) + strlen(e) + 1;
        all = (char *)arena_alloc(a, size, 1);
        snprintf(all, size, "%s%s", o, e);
    }
    ds_remove_dir(dir);
    return all;
}

static bool compare(Found *ours, Found *theirs) {
    static const char *const k_sides[] = { "ours", "the reference compiler's" };
    uint32_t i = 0, j = 0, shown = 0, wrong = 0;
    if (ours->texts.count) qsort(ours->texts.items, ours->texts.count, sizeof(void *), by_text);
    if (theirs->texts.count) qsort(theirs->texts.items, theirs->texts.count, sizeof(void *), by_text);
    while (i < ours->texts.count || j < theirs->texts.count) {
        const char *a = i < ours->texts.count ? (const char *)ours->texts.items[i] : NULL;
        const char *b = j < theirs->texts.count ? (const char *)theirs->texts.items[j] : NULL;
        const int order = !a ? 1 : !b ? -1 : strcmp(a, b);
        if (order != 0) {
            wrong++;
            if (shown++ < 12) printf("  only in %s: %.700s\n", k_sides[order > 0], order < 0 ? a : b);
        }
        i += order <= 0;
        j += order >= 0;
    }
    return wrong == 0;
}

/* Expands `src` and compares, or looks for the reason of the refusal. `least` expansions have to be there. */
static bool run_program(const char *name, const char *src, const char *refuse, uint32_t least) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    SourceFile *sf = ds_parse_or_report(&arena, src, "the program");
    bool ok = sf != NULL;
    uint32_t count = 0;
    if (ok) {
        DsCtx c;
        ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
        const bool done = expand(&c, sf, src);
        if (refuse) {
            ok = false;
            for (uint32_t i = 0; i < c.refusal_count; i++) ok |= strstr(c.refusals[i].why, refuse) != NULL;
            for (uint32_t i = 0; !ok && i < c.refusal_count; i++) printf("  refused for another reason: %s\n", c.refusals[i].why);
            if (c.refusal_count == 0) printf("  nothing was refused\n");
        } else {
            for (uint32_t i = 0; i < c.refusal_count; i++) {
                const char *line = src;
                for (uint32_t k = 1; k < c.refusals[i].loc.line && line; k++) line = strchr(line, '\n') + 1;
                printf("  refused: %s: %.*s\n", c.refusals[i].why, (int)strcspn(line, "\n"), line);
            }
            Found ours = { .c = &c }, theirs = { .c = &c };
            collect(&ours, sf);
            const char *dump = dump_of(&arena, src);
            ok = dump && read_dump(&theirs, dump) && compare(&ours, &theirs) && done;
            if (ours.why) ok = ds_fail("cannot be printed:", ours.why, 2);
            count = theirs.texts.count;
            if (count < least) ok = ds_fail("the reference compiler expanded too little", "", 0);
        }
    }
    printf("%s %s (mode %d): %u expansions\n", ok ? "ok  " : "FAIL", name, g_mode, count);
    arena_free(&arena);
    return ok;
}

#define RULES_AT_ONCE 45

static void add_line(char *src, size_t size, const char *rule) {
    const size_t n = strlen(src);
    snprintf(src + n, size - n, "    let _ = #Rule%s\n", rule);
}

/* The rules from `first` on in one program: five parameters with three pieces, and the rules. */
static bool run_rules(uint32_t first) {
    static char src[1 << 16];
    char name[60];
    uint32_t n = 0;
    snprintf(src, sizeof(src), "%s", k_head);
    for (; n < RULES_AT_ONCE && first + n < DS_COUNT(k_rules); n++) add_line(src, sizeof(src), k_rules[first + n]);
    strcat(src, k_tail);
    snprintf(name, sizeof(name), "rules from %u", first);
    return run_program(name, src, NULL, n + 10);
}

/* Each refused rule is refused for its own reason. */
static bool run_refused_rules(void) {
    static char src[1 << 16];
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < DS_COUNT(k_refused_rules); i++) {
        snprintf(src, sizeof(src), "%s", k_head);
        add_line(src, sizeof(src), k_refused_rules[i][0]);
        strcat(src, k_tail);
        Arena arena;
        arena_init(&arena, 1 << 16);
        SourceFile *sf = ds_parse_or_report(&arena, src, k_refused_rules[i][0]);
        DsCtx c = { .refusal_count = 0 };
        if (sf) {
            ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
            expand(&c, sf, src);
        }
        const char *why = sf && c.refusal_count == 1 ? c.refusals[0].why : "nothing, or too much, was refused";
        if (!sf || c.refusal_count != 1 || k_refused_rules[i][1][0] == '\0' || !strstr(why, k_refused_rules[i][1])) {
            printf("  WHY\t#Rule%s\t%s\n", k_refused_rules[i][0], why);
            wrong++;
        }
        arena_free(&arena);
    }
    printf("%s refused rules (mode %d): %u of %u\n", wrong ? "FAIL" : "ok  ", g_mode, DS_COUNT(k_refused_rules) - wrong, DS_COUNT(k_refused_rules));
    return wrong == 0;
}

/* ---- The same output ---- */

static char *output_of(Arena *a, const char *src) {
    char dir[] = "/tmp/ds_tips.XXXXXX", exe[100], out[200], err[200];
    if (!mkdtemp(dir)) return NULL;
    char *all = NULL;
    snprintf(exe, sizeof(exe), "%s/exe", dir);
    if (compile(dir, src, exe, out, sizeof(out))) {
        const char *run[] = { exe, NULL };
        snprintf(err, sizeof(err), "%s/err", dir);
        const int status = ds_run_program(run, out, err, 20);
        if (status == 0) all = copy_file(a, out);
        else ds_fail("the program does not end well:", copy_file(a, err), 10);
    }
    ds_remove_dir(dir);
    return all;
}

static bool run_output(void) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    SourceFile *sf = ds_parse_or_report(&arena, k_program, "the program");
    DsCtx c;
    ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
    bool ok = sf && expand(&c, sf, k_program);
    for (uint32_t i = 0; i < c.refusal_count; i++) printf("  refused: %s\n", c.refusals[i].why);
    const char *why = NULL, *text = ok ? ds_print_file(&arena, sf, NULL, &why) : NULL;
    if (ok && !text) ok = ds_fail("cannot be printed:", why, 2);
    size_t size = 0;
    if (ok) {
        const char *before = output_of(&arena, k_program), *after = output_of(&arena, text);
        ok = before && after && strcmp(before, after) == 0;
        if (before && after && !ok) ds_fail("before:", before, 60), ds_fail("after:", after, 60);
        size = before ? strlen(before) : 0;
        ok &= size > 2000;
    }
    printf("%s output (mode %d): %zu bytes\n", ok ? "ok  " : "FAIL", g_mode, size);
    arena_free(&arena);
    return ok;
}

/* Every case runs in its own process, a few at a time, and prints its report at once at the end. */
int main(int argc, char **argv) {
    if (!find_toolchain()) return ds_fail("the toolchain was not found", "", 0), 1;
    const uint32_t groups = (DS_COUNT(k_rules) + RULES_AT_ONCE - 1) / RULES_AT_ONCE, programs = DS_COUNT(k_cases);
    const uint32_t all = 2 * (groups + programs + 2); /* in both modes */
    uint32_t failed = 0, cases = 0, running = 0;
    for (uint32_t i = 0; i < all || running > 0;) {
        if (i < all && running < DS_PARALLEL) {
            const uint32_t k = i / 2;
            g_mode = i++ % 2 ? 5 : 6;
            const char *name = k < groups ? "rules" : k < groups + programs ? k_cases[k - groups].name : k == all / 2 - 1 ? "output" : "refused rules";
            if (argc > 1 && !strstr(name, argv[1])) continue;
            fflush(NULL);
            const pid_t pid = fork();
            if (pid == 0) {
                static char buffer[1 << 20];
                setvbuf(stdout, buffer, _IOFBF, sizeof(buffer));
                const struct Case *t = k >= groups && k < groups + programs ? &k_cases[k - groups] : NULL;
                const bool ok = t ? run_program(t->name, t->src, t->refuse, t->refuse ? 0 : 10)
                                  : k < groups ? run_rules(k * RULES_AT_ONCE) : k == all / 2 - 1 ? run_output() : run_refused_rules();
                fflush(NULL);
                _exit(ok ? 0 : 1);
            }
            if (pid < 0) return 1;
            cases++;
            running++;
            continue;
        }
        int status = 0;
        if (wait(&status) < 0) break;
        running--;
        if (WIFSIGNALED(status)) printf("FAIL a case was killed by signal %d\n", WTERMSIG(status));
        failed += status != 0;
    }
    printf("SUMMARY tips: %u runs, %u passed, %u failed; %u rules compared, %u refused\n", cases, cases - failed, failed,
           DS_COUNT(k_rules), DS_COUNT(k_refused_rules));
    return failed > 0;
}
