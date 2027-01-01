private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") } }
private typealias T3 = (R, R, R)
private func t3() -> T3 { (R("1"), R("2"), R("3")) }
private func o3(_ b: Bool) -> T3? { b ? t3() : nil }
private func th() throws -> T3 { t3() }
private func id<T>(_ t: T) -> T { t }
private func n3() -> (T3, R) { (t3(), R("4")) }
private func on3() -> (T3, R)? { n3() }
private func gg<A, B, C>(_ a: A, _ b: B, _ c: C) -> (A, B, C) { (a, b, c) }
private func mix<A>(_ a: A) -> (R, A, R) { (R("m"), a, R("n")) }
private protocol P { func t() -> T3; var v: T3 { get } }
private struct B: P { func t() -> T3 { t3() }; var v: T3 { t3() }; subscript(_ i: Int) -> T3 { t3() }; static func s() -> (Int, T3) { (1, t3()) } }
private class C { func t() -> T3 { t3() }; var st: T3 = (R("s1"), R("s2"), R("s3")); lazy var lz: T3 = t3() }

func elements() {
    let b = Bool.random() || true; let c: any P = B(); let k = C()
    print("# 1"); print(o3(true)!.1.n)
    print("# 2"); print((b ? t3() : t3()).1.n)
    print("# 3"); print({ t3() }().1.n)
    print("# 4"); print(id(t3()).1.n)
    print("# 5"); print(try! th().1.n)
    print("# 6"); print(B().v.1.n)
    print("# 7"); print(B()[1].1.n)
    print("# 8"); print((R("a"), R("b"), R("c")).1.n)
    print("# 9"); print(c.t().1.n)
    print("# 10"); print(c.v.1.n)
    print("# 11"); print([t3()][0].1.n)
    print("# 12"); print(k.t().1.n)
    print("# 13"); print(k.st.1.n)
    print("# 14"); print(k.lz.1.n)
    print("# 15"); if let (x, _, _) = o3(b) { print(x.n) }
    print("# 16"); for (_, y, _) in [t3()] { print(y.n) }
    print("# 17"); if case let (_, _, z)? = o3(true) { print(z.n) }
    print("# 18"); print(on3()!.0.1.n)
    print("# 19"); print(gg(R("a"), 1, R("c")).0.n)
    print("# 20"); print(gg(R("a"), R("b"), R("c")).1.n)
    print("# 21"); print(mix(R("x")).1.n)
    print("# 22"); print(mix(R("x")).0.n)
    print("# 23"); _ = o3(true)!.1
    print("# 24"); _ = o3(true)
    print("# 25"); _ = id(t3())
    print("# 26"); _ = gg(R("a"), R("b"), R("c"))
    print("# 27"); _ = mix(R("x"))
    print("# 28"); _ = [n3()]
    print("# 29"); let _ = n3()
    print("# 31"); let (_, w) = n3(); print(w.n)
    print("# 32"); let ((_, q, _), _) = n3(); print(q.n)
    print("# 33"); print(o3(true)?.1.n as Any)
    print("# 36"); guard let (_, g, _) = o3(b) else { return }; print(g.n)
    print("# 37"); print(B.s().1.1.n)
    print("# 38"); _ = (t3(), R("x"))
    print("# 39"); let (_, (h, _, _)) = (R("x"), t3()); print(h.n)
    print("# 40"); _ = try? th().2
    print("# 41"); _ = (b ? n3() : n3())
    print("# 42"); let e: Any = n3().0; print(e is T3)
    print("# 43"); _ = t3().1.n
    print("# 44"); let u = t3(); print(u.1.n)
}
