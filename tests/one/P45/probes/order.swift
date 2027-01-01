func say(_ s: String) { print(s, terminator: " ") }
struct N: ~Copyable { let n: Int; init(_ n: Int) { self.n = n }; deinit { say("~\(n)") }; func look() { say("look\(n)") } }
final class R { let n: Int; init(_ n: Int) { self.n = n }; deinit { say("~\(n)") }; func look() { say("look\(n)") } }
func eat(_ x: consuming N) { say("eat\(x.n)") }
func eatq(_ x: consuming Quad) { say("eatq") }
struct Quad: ~Copyable { var a: N, b: N, c: N, d: N; init(_ n: Int) { a = N(n); b = N(n + 1); c = N(n + 2); d = N(n + 3) }
    consuming func selfA() { eat(a); say("m") }
    consuming func selfBC() { eat(b); eat(c); say("m") }
    consuming func none() { say("m") }
    mutating func mut() { eat(b); say("m"); self = Quad(90); say("s") }
}
struct Mixed: ~Copyable { var a: N; var i: Int; var r: R; var s: String; var b: N }
struct Outer: ~Copyable { var q: Quad; var z: N }
func la(_ n: Int) { let q = Quad(n); eat(q.a); say("m") }
func lb(_ n: Int) { let q = Quad(n); eat(q.b); say("m") }
func lc(_ n: Int) { let q = Quad(n); eat(q.c); say("m") }
func ld(_ n: Int) { let q = Quad(n); eat(q.d); say("m") }
func lac(_ n: Int) { let q = Quad(n); eat(q.a); eat(q.c); say("m") }
func lbd(_ n: Int) { var q = Quad(n); eat(q.b); eat(q.d); say("m") }
func lall(_ n: Int) { let q = Quad(n); eat(q.d); eat(q.c); eat(q.b); eat(q.a); say("m") }
func pa(_ q: consuming Quad) { eat(q.a); say("m") }
func pb(_ q: consuming Quad) { eat(q.b); say("m") }
func pbd(_ q: consuming Quad) { eat(q.b); eat(q.d); say("m") }
func mixed(_ n: Int) { let m = Mixed(a: N(n), i: 1, r: R(n + 1), s: "x", b: N(n + 2)); eat(m.a); say("m") }
func mixed2(_ n: Int) { let m = Mixed(a: N(n), i: 1, r: R(n + 1), s: "x", b: N(n + 2)); eat(m.b); say("m") }
func outer(_ n: Int) { let o = Outer(q: Quad(n), z: N(n + 4)); eat(o.q.b); say("m") }
func outer2(_ n: Int) { let o = Outer(q: Quad(n), z: N(n + 4)); eatq(o.q); say("m") }
func edge1(_ c: Bool) { let x = N(1); let y = N(2); if c { eat(x); eat(y) } else { say("no") }; say("j") }
func edge2(_ c: Bool) { let x = N(1); let y = N(2); if c { eat(y); eat(x) } else { say("no") }; say("j") }
func edge3(_ c: Bool) { let q = Quad(10); if c { eatq(q) } else { say("no") }; say("j") }
func edge4(_ c: Bool) { let q = Quad(10); if c { eat(q.a); eat(q.c) } else { say("no") }; say("j") }
func edge5(_ c: Bool) { let q = Quad(10); if c { eat(q.a); eat(q.b) } else { say("no"); eat(q.b) }; say("j") }
func edgeR(_ c: Bool) { let x = R(1); let y = R(2); if c { _ = consume x; _ = consume y } else { say("no") }; say("j") }
func io(_ x: inout N, _ c: Bool) { if c { eat(x) } else { say("no") }; say("j"); x = N(5); say("s"); x.look(); say("e") }
func ioR(_ x: inout R, _ c: Bool) { if c { _ = consume x } else { say("no") }; say("j"); x = R(5); say("s"); x.look(); say("e") }
func par(_ x: consuming N, _ c: Bool) { if c { eat(x) } else { say("no") }; say("j"); x = N(6); say("s"); x.look(); say("e") }
func parR(_ x: consuming R, _ c: Bool) { if c { _ = consume x } else { say("no") }; say("j"); x = R(6); say("s"); x.look(); say("e") }
func gen<T: ~Copyable>(_ x: consuming T, _ y: consuming T, _ c: Bool) { if c { drop(x) } else { say("no") }; say("j"); x = y; say("e") }
func drop<T: ~Copyable>(_ x: consuming T) { say("drop") }
func under(_ n: Int) { let x = N(n); _ = x; say("m"); x.look(); say("e") }
func under2(_ x: consuming N) { _ = x; say("m") }
func under3(_ n: Int) { let q = Quad(n); _ = q.a; say("m") }
struct D: ~Copyable { var a: N, b: N, c: N; init(_ n: Int) { a = N(n); b = N(n + 1); c = N(n + 2) }; deinit { say("D"); eat(b); say("dm") } }
struct D2: ~Copyable { var a: N, b: N; let k: Bool; init(_ n: Int, _ k: Bool) { a = N(n); b = N(n + 1); self.k = k }; deinit { say("D"); if k { eat(b) } else { say("no") }; say("dm") } }
func deferred(_ n: Int) { let x = N(n); defer { say("defer"); x.look() }; say("m") }
func closure(_ n: Int) { let x = N(n); let y = N(n + 1); func use(_ f: () -> Void) { f() }; use { x.look() }; eat(y); say("m") }
enum E: ~Copyable { case none, one(N), two(N, N) }
func sw(_ e: consuming E) { switch consume e { case .none: say("none"); case .one(let x): say("one"); x.look(); say("o"); case .two(let x, let y): say("two"); eat(y); x.look(); say("t") }; say("j") }
func sw2(_ e: borrowing E) { switch e { case .none: say("none"); case .one(let x): x.look(); say("o"); case .two(_, let y): y.look(); say("t") }; say("j") }
func sw3(_ n: Int) { let e = E.two(N(n), N(n + 1)); switch consume e { case .two(_, let y): y.look(); say("t"); default: say("d") }; say("j") }
func sw4(_ n: Int) { let e = E.one(N(n)); if case .one(let x) = consume e { x.look(); say("t") } else { say("d") }; say("j") }
func opt(_ n: Int, _ c: Bool) { let e: N? = c ? N(n) : nil; if let x = consume e { x.look(); say("t") } else { say("d") }; say("j") }
func row(_ s: String, _ f: () -> Void) { say(s + ":"); f(); print() }
row("la") { la(10) }; row("lb") { lb(10) }; row("lc") { lc(10) }; row("ld") { ld(10) }; row("lac") { lac(10) }; row("lbd") { lbd(10) }; row("lall") { lall(10) }
row("pa") { pa(Quad(10)) }; row("pb") { pb(Quad(10)) }; row("pbd") { pbd(Quad(10)) }; row("mixed") { mixed(10) }; row("mixed2") { mixed2(10) }; row("outer") { outer(10) }; row("outer2") { outer2(10) }
row("selfA") { Quad(10).selfA() }; row("selfBC") { Quad(10).selfBC() }; row("none") { Quad(10).none() }; row("mut") { var q = Quad(10); q.mut() }
row("edge1t") { edge1(true) }; row("edge1f") { edge1(false) }; row("edge2f") { edge2(false) }; row("edge3f") { edge3(false) }; row("edge4f") { edge4(false) }; row("edge5t") { edge5(true) }; row("edge5f") { edge5(false) }; row("edgeRf") { edgeR(false) }
row("iot") { var x = N(1); io(&x, true) }; row("iof") { var x = N(1); io(&x, false) }; row("ioRt") { var x = R(1); ioR(&x, true) }; row("ioRf") { var x = R(1); ioR(&x, false) }
row("part") { par(N(1), true) }; row("parf") { par(N(1), false) }; row("parRt") { parR(R(1), true) }; row("parRf") { parR(R(1), false) }; row("gent") { gen(N(1), N(2), true) }; row("genf") { gen(N(1), N(2), false) }
row("under") { under(1) }; row("under2") { under2(N(1)) }; row("under3") { under3(10) }; row("D") { _ = D(10) }; row("D2t") { _ = D2(10, true) }; row("D2f") { _ = D2(10, false) }
row("deferred") { deferred(1) }; row("closure") { closure(1) }
row("sw0") { sw(.none) }; row("sw1") { sw(.one(N(1))) }; row("sw2") { sw(.two(N(1), N(2))) }; row("sb1") { sw2(.one(N(1))) }; row("sb2") { sw2(.two(N(1), N(2))) }; row("sw3") { sw3(1) }; row("sw4") { sw4(1) }; row("optt") { opt(1, true) }; row("optf") { opt(1, false) }
