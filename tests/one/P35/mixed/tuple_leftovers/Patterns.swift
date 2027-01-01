private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") }; func go() { print("go") } }
private func t3() -> (R, R, R) { (R("1"), R("2"), R("3")) }
private func n3() -> ((R, R, R), R) { (t3(), R("4")) }
private func m2<A, B>(_ a: A, _ b: B) -> (A, R, B) { (a, R("m"), b) }
private func m4<A>(_ a: A) -> (R, (A, R), R) { (R("m"), (a, R("k")), R("n")) }
private func m5<A, B>(_ a: A, _ b: B) -> (A, R, B, Any, Any, R) { (a, R("m"), b, R("x"), R("y"), R("z")) }
private func ann() -> (Any, Any) { (R("p"), R("q")) }
private func id<T>(_ t: T) -> T { t }
private struct S { var a: R; var t: (R, R); var c: R }
private func s() -> S { S(a: R("a"), t: (R("t0"), R("t1")), c: R("c")) }
private enum E { case a((R, R), R), b(R, (R, Int), R), c }
private func e(_ i: Int) -> E { i == 0 ? .a((R("1"), R("2")), R("3")) : i == 1 ? .b(R("4"), (R("5"), 6), R("7")) : .c }
private func o3(_ b: Bool) -> (R, R, R)? { b ? t3() : nil }
private final class H { var p = (R("h0"), R("h1")); func q() -> (R, R) { p } }

func patterns() {
    let yes = Bool.random() || true
    print("# 4"); let _ = ann()
    print("# 6"); let _ = m4(R("a"))
    print("# 7"); s().a.go()
    print("# 10"); switch m2(R("a"), R("b")) { case (_, let m, _): m.go() }
    print("# 11"); switch m4(R("a")) { case (_, (_, let k), _): k.go() }
    print("# 12"); switch id(n3()) { case ((_, let k, _), _): k.go() }
    print("# 13"); if case .a = e(0) { print("in") }
    print("# 14"); if case .a(let x, _) = e(0) { x.0.go() }
    print("# 15"); if case .b(_, _, let x) = e(1) { x.go() }
    print("# 16"); if case .b(_, (_, 6), let x) = e(1) { x.go() }
    print("# 17"); if case .a((_, let x), _) = e(0) { x.go() }
    print("# 18"); switch e(0) { case .a((_, let x), _): x.go(); default: break }
    print("# 19"); if case (_, let x, _)? = o3(yes) { x.go() }
    print("# 20"); if let ((_, x, _), _) = Optional(n3()) { x.go() }
    print("# 21"); guard let (_, _, g) = Optional(m2(R("a"), R("b"))) else { return }; g.go()
    print("# 22"); if let (_, x) = Optional(ann()) { print(x is R) }
    print("# 23"); (yes ? id(t3()) : t3()).1.go()
    print("# 24"); for ((_, x, _), _) in [n3()] { x.go() }
    print("# 25"); id(H()).p.1.go()
    print("# 26"); H().q().0.go()
    print("# 27"); _ = H().p
    print("# 28"); let (_, w) = H().p; w.go()
    print("# 29"); t3().1.go(); t3().0.go()
    print("# 30"); { (x: (R, R, R)) in x.1.go() }(t3())
}
