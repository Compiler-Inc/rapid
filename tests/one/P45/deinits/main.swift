func say(_ s: String) { print(s, terminator: " ") }
struct N: ~Copyable { let n: Int; init(_ n: Int) { self.n = n }; deinit { say("~\(n)") } }
final class R { let n: Int; init(_ n: Int) { self.n = n }; deinit { say("r\(n)") } }
func eat(_ x: consuming N) { say("eat\(x.n)") }
func look(_ x: borrowing N) { say("look\(x.n)") }
func number(_ n: Int) { say("n\(n)") }
func after() { say("after") }
func body() { say("body") }
func line(_ name: String) { print("|", name) }
do { let d = D(r: R(1), n: 2, m: N(3)); number(d.n) }
line("stock destroys")
do { let d = Eater(m: N(4), k: N(5)); look(d.k) }
line("eater")
do { let d = Early(on: true, m: N(6)); look(d.m) }
do { let d = Early(on: false, m: N(7)); look(d.m) }
line("early")
drop(D(r: R(8), n: 9, m: N(10))); line("drop")
dropHolder(Holder(d: D(r: R(11), n: 12, m: N(13)), r: R(14))); line("holder")
dropBoth(Both(t: Token(), n: Num(n: 15)), Token(), Num(n: 16)); line("no fields, trivial fields")
