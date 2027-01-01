func say(_ s: String) { print(s, terminator: " ") }
struct N: ~Copyable { let r: R; let n: Int; init(_ n: Int) { self.n = n; r = R(n + 100) }; deinit { say("~\(n)") } }
final class R { let n: Int; init(_ n: Int) { self.n = n }; deinit { say("r\(n)") } }
struct Pair: ~Copyable { var a: N; var b: N }
enum Choice: ~Copyable { case none, one(N), two(N, Int), plain(Int) }
func eat(_ x: consuming N) { say("eat\(x.n)") }
func look(_ x: borrowing N) { say("look\(x.n)") }
func hold(_ x: consuming R) { say("hold\(x.n)") }
func after() { say("after") }
func between() { say("between") }
func choice() { say("choice") }
func end() { say("end") }
func give() { say("give") }
func gone() { say("gone") }
func maybe() { say("maybe") }
func mid() { say("mid") }
func pair() { say("pair") }
func taken() { say("taken") }
func untouched() { say("untouched") }
func line(_ name: String) { print("|", name) }

for c in [true, false] {
  branch(c, N(1)); line("branch")
  onOnePath(c, N(2)); line("onOnePath")
  early(c, N(3)); line("early")
  partOnOnePath(c, Pair(a: N(4), b: N(5))); line("partOnOnePath")
}
parts(Pair(a: N(6), b: N(7))); line("parts")
do { var x = N(8); again(&x, N(9)); line("again") }
line("end of again")
do { let y = give(N(10)); look(y) }
line("give")
untouched(N(11)); line("untouched")
untouchedPair(Pair(a: N(12), b: N(13))); line("untouchedPair")
maybe(N(14)); maybe(nil); line("maybe")
choose(.none); choose(.one(N(15))); choose(.two(N(16), 1)); choose(.plain(2)); line("choose")
do { let r = taken(R(17)); say("got\(r.n)") }
line("taken")
forward(R(18)); line("forward")
do { let r = copied(R(19)); say("got\(r.n)") }
line("copied")
