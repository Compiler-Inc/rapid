private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") }; func go() { print("go") } }
private func on() -> ((R, R), R)? { ((R("1"), R("2")), R("3")) }
private func n2() -> ((R, R), R) { ((R("1"), R("2")), R("3")) }
private enum G<T> { case a((T, R), T), z }
private func g<T>(_ t: T, _ u: T) -> G<T> { .a((t, R("k")), u) }
private func id<T>(_ t: T) -> T { t }
private func f3() -> (() -> Void, R, (Int) -> Int) { let a = R("fa"), b = R("fb"); return ({ a.go() }, R("f"), { b.go(); return $0 }) }
private struct Q<T> { var v: (T, R); func out() -> ((T, R), T) { (v, v.0) } }

func generics() {
    print("# 5"); if case .some = on() { print("in") }
    print("# 6"); if case (_, let x) = n2() { x.go() }
    print("# 7"); let (_, a) = n2(); a.go()
    print("# 8"); let (b, _) = n2(); b.1.go()
    print("# 9"); let (_, c) = id(n2()); c.go()
    print("# 10"); switch n2() { case (_, let x): x.go() }
    print("# 12"); switch id(n2()) { case (_, let x): x.go() }
    print("# 13"); if case .a = g(R("x"), R("y")) { print("in") }
    print("# 14"); if case .a((_, let x), _) = g(R("x"), R("y")) { x.go() }
    print("# 15"); if case .a(_, let x) = g(R("x"), R("y")) { x.go() }
    print("# 16"); f3().0()
    print("# 17"); _ = f3().2(3)
    print("# 18"); let (h, _, _) = f3(); h()
    print("# 19"); _ = f3()
    print("# 20"); let (_, _, k) = f3(); print(k(3))
    print("# 21"); Q(v: (R("q"), R("w"))).out().0.1.go()
    print("# 22"); _ = Q(v: (R("q"), R("w"))).out()
    print("# 23"); let (_, z) = Q(v: (3, R("w"))).out(); print(z)
    print("# 24"); print(Q(v: (3, R("w"))).out().0.0)
    print("# 25"); while case (_, let x)? = on() { x.go(); break }
    print("# 26"); for case (_, let x)? in [on()] { x.go() }
    print("# 27"); guard let (_, y) = on() else { return }; y.go()
    print("# 28"); guard case ((_, let w), _)? = on() else { return }; w.go()
    print("# 29"); do { let (_, m) = n2(); m.go() }
    print("# 30"); { let (_, m) = n2(); m.go() }()
}
