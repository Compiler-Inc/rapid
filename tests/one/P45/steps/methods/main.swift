func say(_ s: String) { print(s, terminator: " ") }
struct N: ~Copyable { let n: Int; init(_ n: Int) { self.n = n }; deinit { say("~\(n)") } }
final class R { let n: Int; init(_ n: Int) { self.n = n }; deinit { say("r\(n)") } }
struct Err: Error {}
func eat(_ x: consuming N) { say("eat\(x.n)") }
func look(_ x: borrowing N) { say("look\(x.n)") }
func number(_ n: Int) { say("n\(n)") }
func after() { say("after") }
func body() { say("body") }
func line(_ name: String) { print("|", name) }
use(M(m: N(1), r: R(2)), N(3)); line("use")
rep(M(m: N(4), r: R(5)), M(m: N(6), r: R(7))); line("replace")
do { let m = M.through(M(m: N(8), r: R(9))); m.peek() }
line("through")
struct M: ~Copyable { var m: N; var r: R; }
