private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") }; func go() { print("go") } }
private func t3() -> (R, R, R) { (R("1"), R("2"), R("3")) }
private func n3() -> ((R, R, R), R) { (t3(), R("4")) }
private func m2<A, B>(_ a: A, _ b: B) -> (A, R, B) { (a, R("m"), b) }
private func m3<A, B>(_ a: A, _ b: B) -> (R, A, B, R) { (R("m"), a, b, R("n")) }
private func m4<A>(_ a: A) -> (R, (A, R), R) { (R("m"), (a, R("k")), R("n")) }
private func gg<A, B, C>(_ a: A, _ b: B, _ c: C) -> (A, B, C) { (a, b, c) }
private func an(_ b: Bool) -> (R, Any, R) { (R("p"), R("q"), R("r")) }
private func ann() -> (Any, Any) { (R("p"), R("q")) }
private func id<T>(_ t: T) -> T { t }
private struct S { var a: R; var t: (R, R); var c: R }
private func s() -> S { S(a: R("a"), t: (R("t0"), R("t1")), c: R("c")) }
private func ss() -> (S, R) { (s(), R("o")) }
private func un<T>(_ t: T) { print("# u1"); let k = { (t, R("w"), t) }; _ = k(); print("# u2"); _ = k().1; print("# u3"); print(k().1.n) }

func results() {
    print("# 1"); _ = m2(R("a"), R("b"))
    print("# 2"); _ = m2(R("a"), R("b")).0
    print("# 3"); print(m2(R("a"), R("b")).1.n)
    print("# 4"); print(m2(R("a"), R("b")).2.n)
    print("# 5"); _ = m3(R("a"), R("b"))
    print("# 6"); print(m3(R("a"), R("b")).0.n)
    print("# 7"); _ = m4(R("a"))
    print("# 8"); print(m4(R("a")).1.1.n)
    print("# 9"); print(m4(R("a")).0.n)
    print("# 10"); _ = an(true)
    print("# 11"); _ = an(true).0
    print("# 12"); print(an(true).0.n)
    print("# 13"); print(an(true).1 is R)
    print("# 14"); _ = ann()
    print("# 15"); print(ann().0 is R)
    print("# 16"); print(id(n3()).0.1.n)
    print("# 17"); _ = id(n3())
    print("# 18"); _ = id(n3()).0
    print("# 21"); _ = ss()
    print("# 24"); print(ss().1.n)
    print("# 25"); let (a, _, _) = m2(R("a"), R("b")); print(a.n)
    print("# 26"); let (_, _, b) = id(t3()); print(b.n)
    print("# 27"); let (_, (c, _), _) = m4(R("a")); print(c.n)
    print("# 28"); let (_, d, _) = gg(R("a"), R("b"), R("c")); print(d.n)
    print("# 30"); un(R("T"))
    print("# 31"); un(3)
    print("# 32"); let (_, g) = ann(); print(g is R)
    print("# 33"); let (p, _, _) = an(true); print(p.n)
    print("# 34"); switch t3() { case (let p, _, _): print(p.n) }
    print("# 35"); switch t3() { case (_, let p, _): p.go() }
    print("# 39"); id(t3()).1.go()
    print("# 40"); t3().1.go()
    print("# 41"); gg(R("a"), R("b"), R("c")).1.go()
    print("# 42"); let o: (R, R, R)? = t3(); _ = o!.1
    print("# 43"); let f = t3().1.go; f()
    print("# 44"); let w = n3().0; print(w.1.n)
    print("# 45"); let x = (t3(), 5).0.2; print(x.n)
}
