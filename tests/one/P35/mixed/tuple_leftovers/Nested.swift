private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") }; func go() -> Int { print("go"); return 1 } }
private struct S { var a: R; var b: R; var t: (R, R) }
private func trip() -> (x: R, y: (R, Int), z: R) { (R("x"), (R("y"), 5), R("z")) }
private func deep() -> (R, (R, (R, R)), R) { (R("a"), (R("b"), (R("c"), R("d"))), R("e")) }
private func four() -> (R, R, R, R) { (R("1"), R("2"), R("3"), R("4")) }
private func str() -> (S, R) { (S(a: R("sa"), b: R("sb"), t: (R("t0"), R("t1"))), R("o")) }
private func opt() -> (R?, (R, R?))  { (R("p"), (R("q"), nil)) }
private func pair() -> (R, R) { (R("u"), R("v")) }
private func gen<T>(_ t: T) -> (T, (T, R)) { (t, (t, R("g"))) }
private func use(_ r: R) { print("use", r.n) }

func nested() {
    print("# 1"); _ = trip().y.0.n
    print("# 2"); let z = trip().z; print(z.n)
    print("# 3"); let x = trip().x; print(x.n)
    print("# 4"); let y = trip().y; print(y.0.n)
    print("# 5"); let y0 = trip().y.0; print(y0.n)
    print("# 6"); _ = trip().y.1
    print("# 7"); print(deep().1.1.0.n)
    print("# 8"); _ = deep().1.1
    print("# 9"); _ = deep().1
    print("# 10"); _ = deep().0
    print("# 11"); print(four().1.n)
    print("# 12"); _ = four().2
    print("# 13"); use(four().3)
    print("# 17"); print(opt().1.0.n)
    print("# 18"); print(opt().0?.n as Any)
    print("# 19"); _ = pair().0
    print("# 20"); _ = trip()
    print("# 21"); _ = deep()
    print("# 22"); _ = trip().z.go()
    print("# 23"); _ = trip().y.0.go()
    print("# 24"); let (a, (b, _), _) = trip(); print(a.n, b.n)
    print("# 26"); let (_, (_, (c, _)), _) = deep(); print(c.n)
    print("# 27"); _ = gen(R("t")).1.1.n
    print("# 28"); _ = gen(1).1.1
    print("# 29"); _ = gen(R("t")).1.0
    print("# 30"); if trip().y.1 == 5 { print("five") }
    print("# 31"); switch trip().y { case (let r, 5): print(r.n); default: break }
    print("# 32"); let (p, q) = trip().y; print(p.n, q)
    print("# 33"); var v = trip(); v.y.0 = R("new"); print("set"); v.y = (R("n2"), 1); print("end")
}
