private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") }
  func t(_ b: Bool) throws -> R { if b { throw E(r: R("err")) }; return self }; func typed(_ b: Bool) throws(E) -> Int { if b { throw E(r: R("terr")) }; return 1 }; func g<X: Error>(_ x: X) throws(X) -> Int { throw x }; func en(_ b: Bool) throws(N) { throw .b(R("nerr")) } }
private struct E: Error { let r: R }
private enum N: Error { case a, b(R) }
private final class CE: Error { deinit { print("-CE") } }
private func two(_ a: Int, _ b: Int) -> Int { a }
private func th(_ r: R, _ m: R) throws -> Int { throw E(r: R("therr")) }
private func thc(_ r: R) throws { throw CE() }
private func opt(_ r: R) -> R? { r }
private func gen<X: Error>(_ x: X) { _ = try? R("gi").g(x); print("o") }
private func rethrow(_ r: R, _ f: () throws -> Int) rethrows -> Int { try f() }
private func mk(_ b: Bool) throws -> (R, Int) { if b { throw E(r: R("mkerr")) }; return (R("mk"), 1) }
private struct S { let r: R; init(_ r: R) throws { self.r = r; throw E(r: R("serr")) } }
private class K { let r: R; init(_ r: R) throws { self.r = r; throw E(r: R("kerr")) } }
private func arr(_ r: R) throws -> [Int] { throw E(r: R("aerr")) }
private func dflt(_ r: R = R("df"), _ x: Int = 1) throws -> Int { throw E(r: R("derr")) }
func optionals() {
    print("# 1"); _ = try? two(R("a").typed(false), R("b").typed(true)); print("o")
    print("# 2"); _ = try? two(R("a").typed(true), R("b").typed(true)); print("o")
    print("# 3"); _ = try? R("c").typed(true); print("o")
    print("# 4"); gen(E(r: R("ge")))
    print("# 5"); _ = try? R("d").en(true); print("o")
    print("# 6"); do { _ = try R("e").t(true) } catch {}; print("o")
    print("# 7"); do { _ = try R("f").t(true) } catch _ {}; print("o")
    print("# 8"); do { _ = try R("g").t(true) } catch { print("in") }; print("o")
    print("# 9"); do { let l = R("l"); _ = try R("h").t(true); print(l.n) } catch {}; print("o")
    print("# 11"); do { try R("j").en(true) } catch .a { print("a") } catch { print("b") }; print("o")
    print("# 13"); _ = try? th(R("m"), R("n")); print("o")
    print("# 14"); try? thc(R("p")); print("o")
    print("# 15"); print((try? opt(R("q"))?.t(true).n) as Any)
    print("# 16"); _ = try? rethrow(R("r")) { try R("s").typed(true) }; print("o")
    print("# 17"); if let x = try? mk(true).0 { print(x.n) } else { print("else") }
    print("# 18"); let v = (try? R("u").typed(true)) ?? 7; print(v)
    print("# 19"); guard let w = try? R("v").typed(true) else { print("guard"); return rest() }; print(w)
}
private func rest() {
    print("# 20"); _ = try? S(R("w")); print("o")
    print("# 21"); _ = try? K(R("x")); print("o")
    print("# 22"); for i in (try? arr(R("y"))) ?? [3] { print(i) }
    print("# 23"); _ = try? dflt(); print("o")
    print("# 24"); _ = try? (try? R("z").typed(true)); print("o")
    print("# 25"); do { try { _ = try R("aa").t(true) }() } catch { print("c") }
    print("# 26"); _ = try? { _ = try R("bb").t(true) }(); print("o")
    print("# 27"); _ = try? R("cc").t(false).t(true); print("o")
    print("# 28"); _ = try? { throw E(r: R("dd")) }(); print("o")
    print("# 29"); let a: Any? = try? R("ee").t(true); print(a == nil)
    print("# 30"); _ = try? [R("ff").typed(true), 2]; print("o")
    print("# 31"); _ = try? th(R("gg"), R("hh").t(false)); print("o")
    print("# 32"); _ = try? String(describing: R("ii").typed(true)); print("o")
}
