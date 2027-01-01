struct NC: ~Copyable { let n: Int; init(_ n: Int) { self.n = n }; deinit { print("deinit", n) }
    borrowing func look() { print("look", n) }
    consuming func end() { print("end", n) }
    consuming func quiet() { print("quiet", n); discard self }
    consuming func maybe(_ c: Bool) { if c { print("discard"); discard self } else { print("keep"); _ = consume self }; print("out") }
    mutating func swap(_ m: Int) { self = NC(m) }
}
final class Ref { let n: Int; init(_ n: Int) { self.n = n }; deinit { print("ref", n) } }
func say(_ s: String) { print(s) }
func eat(_ x: consuming NC) { print("eat", x.n) }
func eatEmpty(_ x: consuming NC) { print("ate") }
func peek(_ x: borrowing NC) { print("peek", x.n) }
func change(_ x: inout NC) { x = NC(x.n + 100) }
func make(_ n: Int) -> NC { NC(n) }
func local(_ n: Int) { let x = NC(n); x.look(); say("last"); }
func localEat(_ n: Int) { let x = NC(n); peek(x); eat(x); say("last") }
func branch(_ n: Int, _ c: Bool) {
    let x = NC(n)
    if c { eat(x); say("yes") } else { say("no") }
    say("joined")
}
func branchVar(_ n: Int, _ c: Bool) {
    var x = NC(n)
    if c { eat(x); say("yes") } else { say("no") }
    say("joined")
    x = NC(n + 1)
    say("set")
    x.look()
    say("end")
}
func three(_ n: Int, _ k: Int) {
    let x = NC(n)
    switch k { case 0: eat(x); say("zero"); case 1: say("one"); x.look(); say("one end"); default: say("other") }
    say("joined")
}
func nested(_ n: Int, _ a: Bool, _ b: Bool) {
    let x = NC(n)
    if a { if b { eat(x); say("ab") } else { say("a only") }; say("inner") } else { say("not a") }
    say("joined")
}
func early(_ n: Int, _ c: Bool) { let x = NC(n); if c { eat(x); return }; say("late") }
func early2(_ n: Int, _ c: Bool) { let x = NC(n); if c { say("leaving"); return }; eat(x); say("late") }
func loop(_ n: Int) { var x = NC(n); for i in 1...2 { eat(x); say("round"); x = NC(n + i) }; say("done") }
func two(_ n: Int) { let a = NC(n); let b = NC(n + 1); a.look(); say("two"); b.look() }
func reset(_ n: Int) { var x = NC(n); x = NC(n + 1); say("reset"); x.swap(n + 2); say("swapped"); change(&x); say("changed") }
func ret(_ n: Int, _ c: Bool) -> NC { let x = NC(n); let y = NC(n + 1); if c { return x }; return y }
func late(_ n: Int, _ c: Bool) { let x: NC; if c { x = NC(n) } else { x = NC(n + 1) }; x.look(); say("end") }
struct Pair: ~Copyable { var a: NC; var b: NC; var r: Ref }
func pair(_ n: Int) { let p = Pair(a: NC(n), b: NC(n + 1), r: Ref(n + 2)); p.a.look(); say("pair") }
func partial(_ n: Int) { let p = Pair(a: NC(n), b: NC(n + 1), r: Ref(n + 2)); eat(p.a); say("partial") }
func partialConsume(_ p: consuming Pair) { eat(p.b); say("partial 2") }
func partialVar(_ n: Int) { var p = Pair(a: NC(n), b: NC(n + 1), r: Ref(n + 2)); eat(p.a); say("mid"); p = Pair(a: NC(n + 3), b: NC(n + 4), r: Ref(n + 5)); say("refilled") }
func dropped(_ n: Int) { _ = NC(n); say("dropped"); NC(n + 1).look(); say("temp") }
func moved(_ n: Int) { let x = NC(n); let y = x; say("moved"); y.look() }
func moved2(_ n: Int) { let x = NC(n); let y = consume x; say("moved"); y.look() }
func captured(_ n: Int) { let x = NC(n); let f = { x.look() }; f(); say("captured") }
do {
    local(1); localEat(2); branch(3, true); branch(4, false); branchVar(10, true); branchVar(12, false)
    three(20, 0); three(21, 1); three(22, 2); nested(23, true, true); nested(24, true, false); nested(25, false, false)
    early(30, true); early(31, false); early2(32, true); early2(33, false); loop(40); two(50); reset(60); eat(ret(70, true)); eat(ret(72, false))
    late(80, true); late(82, false); pair(90); partial(93); partialConsume(Pair(a: NC(96), b: NC(97), r: Ref(98))); partialVar(100)
    dropped(110); moved(112); moved2(113); captured(114); eatEmpty(NC(115))
    NC(120).end(); NC(121).quiet(); NC(122).maybe(true); NC(123).maybe(false)
}
