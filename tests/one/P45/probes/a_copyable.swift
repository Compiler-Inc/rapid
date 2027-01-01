final class Ref { let n: Int; init(_ n: Int) { self.n = n }; deinit { print("deinit", n) } }
struct Two { var a: Ref; var b: Ref }
func use(_ r: Ref) { print("use", r.n) }
func say(_ s: String) { print(s) }

func letAll(_ n: Int) { let x = Ref(n); use(x); let y = consume x; say("after"); use(y); say("end") }
func letDrop(_ n: Int) { let x = Ref(n); _ = consume x; say("after drop") }
func letBranch(_ n: Int, _ c: Bool) {
    let x = Ref(n)
    say("start")
    if c { _ = consume x; say("yes") } else { say("no") }
    say("joined")
}
func varAgain(_ n: Int) { var x = Ref(n); _ = consume x; say("gone"); x = Ref(n + 1); use(x); say("end") }
func varBranchAgain(_ n: Int, _ c: Bool) {
    var x = Ref(n)
    if c { _ = consume x; say("yes") } else { say("no") }
    say("joined")
    x = Ref(n + 1)
    say("set")
    use(x)
}
func loop(_ n: Int) {
    var x = Ref(n)
    for i in 1...2 { _ = consume x; say("round"); x = Ref(n + i) }
    say("done")
}
func param(_ x: consuming Ref) { say("in"); let y = consume x; say("moved"); use(y) }
func paramPlain(_ x: consuming Ref) { say("in"); use(x); say("out") }
func paramSet(_ x: consuming Ref) { x = Ref(x.n + 1); use(x) }
func owned(_ x: __owned Ref) { let y = consume x; use(y) }
func borrowed(_ x: borrowing Ref) -> Ref { say("b"); return copy x }
func copies(_ x: Ref) -> Ref { let y = copy x; return y }
func trivial(_ x: consuming Int) -> Int { let y = consume x; return y + 1 }
func generic<T>(_ x: consuming T) -> T { let y = consume x; return y }
func genericLocal<T>(_ x: T) { let y = x; _ = consume y; say("g") }
func genericCopy<T>(_ x: borrowing T) -> T { copy x }
func early(_ n: Int, _ c: Bool) {
    let x = Ref(n)
    if c { _ = consume x; say("early"); return }
    say("late")
}
func twoVars(_ n: Int) { let t = Two(a: Ref(n), b: Ref(n + 1)); let u = consume t; say("two"); use(u.a) }
struct S { var r: Ref; consuming func take() -> Ref { say("take"); return r }; borrowing func look() { say("look") }
    consuming func moveSelf() -> S { let s = consume self; return s } }
do {
    letAll(1); letDrop(2); letBranch(3, true); letBranch(4, false)
    varAgain(5); varBranchAgain(10, true); varBranchAgain(12, false); loop(20)
    param(Ref(30)); paramPlain(Ref(31)); paramSet(Ref(32)); owned(Ref(34))
    let r = Ref(40); use(borrowed(r)); use(copies(r)); print(trivial(6)); use(generic(r)); genericLocal(Ref(41)); use(genericCopy(r))
    early(50, true); early(51, false); twoVars(60)
    let s = S(r: Ref(70)); s.look(); use(s.take()); use(S(r: Ref(71)).moveSelf().r)
}
