private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") }; func t(_ b: Bool) throws -> R { if b { throw E(r: R("err")) }; return self }; func ty(_ b: Bool) throws(E) -> Int { if b { throw E(r: R("terr")) }; return 1 }; func en(_ b: Bool) throws(N) -> Int { if b { throw .b(R("nerr")) }; return 1 } }
private struct E: Error { let r: R }
private enum N: Error { case a, b(R) }
private final class CE: Error { let r = R("ce") }
private func see(_ r: R) {}
private func mk() -> any Error { E(r: R("mk")) }
private func two(_ a: Int, _ b: Int) throws -> Int { a }
private func j2(_ b: Bool) { do { let l = R("l"); if b { throw E(r: R("dir")) }; _ = try l.t(true) } catch _ { print("in") }; print("o") }
private func j6(_ b: Bool) { do { let l = R("l"); see(l); if b { throw E(r: R("d1")) }; throw N.b(R("d2")) } catch _ { print("in") }; print("o") }
private func j7(_ b: Bool, _ c: Bool) { do { let l = R("l"); see(l); _ = try R("a").ty(b); _ = try R("b").en(c); _ = try R("c").t(true) } catch _ { print("in") }; print("o") }
private func j8(_ b: Bool, _ c: Bool) { do { let l = R("l"); see(l); guard b else { throw N.a }; _ = try R("c").t(c); print("fine") } catch _ { print("in") }; print("o") }
private func j9() { do { let l = R("l"); see(l); throw E(r: R("d9")) } catch _ { print("in"); return } }
private func j10() -> Int { do { throw E(r: R("d10")) } catch _ { print("in"); return 1 } }
private func j11(_ g: R) { do { throw E(r: g) } catch is N { print("n") } catch _ { print("in") }; print("o") }
private func j12<X: Error>(_ x: X) { do { let l = R("l"); see(l); throw x } catch _ { print("in") }; print("o") }
private func j13<X: Error>(_ x: X, _ f: (X) throws(X) -> Int) { _ = try? f(x); print("o"); do { _ = try f(x) } catch _ { print("in") }; print("o") }
func boxes() {
    print("# 1"); j2(true)
    print("# 2"); j2(false)
    print("# 3"); j6(true)
    print("# 4"); j6(false)
    print("# 5"); j7(true, true)
    print("# 6"); j7(false, true)
    print("# 7"); j7(false, false)
    print("# 8"); j8(false, true)
    print("# 9"); j8(true, true)
    print("# 10"); j8(true, false)
    print("# 11"); j9(); print("o")
    print("# 12"); print(j10())
    print("# 13"); j11(R("g"))
    print("# 14"); j12(E(r: R("x")))
    print("# 15"); j13(E(r: R("y"))) { x throws(E) in throw E(r: R("z")) }
    print("# 16"); do { let l = R("l"); see(l); throw mk() } catch _ { print("in") }; print("o")
    print("# 17"); do { let e = mk(); let l = R("l"); see(l); throw e } catch _ { print("in") }; print("o")
    print("# 18"); do { let l = R("l"); see(l); throw CE() } catch _ { print("in") }; print("o")
    print("# 19"); _ = try? two(R("a").ty(true), R("b").en(true)); print("o")
    print("# 20"); _ = try? two(R("a").ty(false), R("b").en(true)); print("o")
    print("# 21"); do { _ = try R("a").ty(true) } catch _ { print("in") }; print("o")
    print("# 22"); do { _ = try R("a").ty(true) } catch { print("in") }; print("o")
    print("# 23"); do throws(any Error) { _ = try R("a").ty(true) } catch _ { print("in") }; print("o")
    print("# 24"); do throws(any Error) { _ = try R("a").ty(true) } catch { print("in") }; print("o")
    print("# 25"); for i in 0..<2 { do { let l = R("l\(i)"); see(l); throw E(r: R("d")) } catch _ { print("in"); if i == 0 { continue }; break } }; print("o")
    print("# 26"); do { throw E(r: R("a")) } catch _ { do { throw E(r: R("b")) } catch _ { print("in") }; print("mid") }; print("o")
    print("# 27"); do { let l = R("l"); see(l); throw E(r: R("a")) } catch { print("in") }; print("o")
    print("# 28"); do { let l = R("l"); see(l); throw E(r: R("a")) } catch is E { print("in") } catch _ {}; print("o")
}
