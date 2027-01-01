private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") }; func ty(_ b: Bool) throws(E) -> Int { if b { throw E(r: R("terr")) }; return 1 }; func t(_ b: Bool) throws -> Int { if b { throw E(r: R("err")) }; return 1 } }
private struct E: Error { let r: R }
private func see(_ r: R) {}
private func two(_ a: Int, _ b: Int) throws -> Int { throw E(r: R("two")) }
private func p(_ a: Bool, _ b: Bool) { do { _ = try R("a").ty(a); _ = try R("b").ty(b) } catch _ { print("in") }; print("o") }
private func q(_ a: Bool) { do throws(E) { let l = R("l"); see(l); if a { throw E(r: R("d1")) }; throw E(r: R("d2")) } catch _ { print("in") }; print("o") }
private func s(_ a: Bool) { do throws(E) { if a { throw E(r: R("d1")) }; _ = try R("b").ty(true) } catch _ { print("in") }; print("o") }
private func w(_ a: Bool, _ b: Bool) { _ = try? two(R("a").t(a), R("b").t(b)); print("o") }
private func z(_ a: Bool, _ b: Bool) { _ = try? (R("a").ty(a), R("b").ty(b), R("c").ty(true)); print("o") }
private func dead() { do { _ = try R("a").t(true); if false { throw E(r: R("never")) } } catch _ { print("in") }; print("o") }
private func rep() { for i in 0..<2 { do { _ = try R("a\(i)").t(i == 0); throw E(r: R("e\(i)")) } catch _ { print("in") } } }
private func var1() { let e: any Error = E(r: R("v")); do { let l = R("l"); see(l); throw e } catch _ { print("in") }; print("o") }
private func var2() { let e = E(r: R("v")); do { let l = R("l"); see(l); throw e } catch _ { print("in") }; print("o") }
private func tern(_ b: Bool) { do { throw b ? E(r: R("x")) : E(r: R("y")) } catch _ { print("in") }; print("o") }
private func fin(_ b: Bool) throws { do { _ = try R("a").t(true) } catch _ { print("in"); throw E(r: R("again")) } }
func places() { print("# 1"); p(true, false)
    print("# 2"); p(false, true)
    print("# 3"); q(true)
    print("# 4"); q(false)
    print("# 5"); s(true)
    print("# 6"); s(false)
    print("# 7"); w(true, false)
    print("# 8"); w(false, true)
    print("# 9"); w(false, false)
    print("# 10"); z(true, true)
    print("# 11"); z(false, false)
    print("# 12"); dead()
    print("# 13"); rep()
    print("# 14"); var1()
    print("# 15"); var2()
    print("# 16"); tern(true)
    print("# 17"); try? fin(true); print("o")
    print("# 18"); genm { E(r: R("gm")) }
    print("# 19"); genb { E(r: R("gb")) } }
private func genm<X: Error>(_ m: () -> X) { do { let l = R("l"); see(l); throw m() } catch _ { print("in") }; print("o") }
private func genb<X: Error>(_ m: () -> X) { do { let l = R("l"); see(l); let e: any Error = m(); throw e } catch _ { print("in") }; print("o") }
