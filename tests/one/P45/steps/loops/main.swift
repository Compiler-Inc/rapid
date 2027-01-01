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
do { var i = 0; loop(N(1)) { i += 1; return i < 4 } }
line("loop")
do { var i = 0; loop(N(2)) { i += 1; return i % 2 == 1 && i < 5 } }
line("loop to the end")
do { var i = 0; refill(N(3), { i += 1; return i < 3 }, { N(30 + i) }) }
line("refill")
look(ternary(true, N(6), N(7))); line("yes"); look(ternary(false, N(8), N(9))); line("no")
