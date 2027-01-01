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
late(true, N(1), N(2)); late(false, N(3), N(4)); line("late"); lateEat(true, N(5), N(6)); lateEat(false, N(7), N(8)); line("lateEat"); again(true, N(9), N(10)); again(false, N(11), N(12)); line("again")
