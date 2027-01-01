import Foundation
private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") }; func t(_ b: Bool) throws -> R { if b { throw E(r: R("err")) }; return self }; func a(_ b: Bool) async throws -> R { if b { throw E(r: R("aerr")) }; return self }; func v(_ b: Bool) throws { if b { throw E(r: R("verr")) } } }
private struct E: Error { let r: R }
private enum N: Error { case a, b(R) }
private final class NE: NSError, @unchecked Sendable { deinit { print("-NE") } }
private func ask(_ s: String) -> Bool { print(s); return true }
private func see(_ r: R) {}
private struct Big { var a: R, b: R; mutating func m(_ x: R) throws { b = x; throw E(r: R("merr")) } }
func clauses() {
    print("# 1"); do { defer { print("defer") }; _ = try R("a").t(true) } catch _ {}; print("o")
    print("# 2"); do { let l = R("l"); see(l); throw E(r: R("direct")) } catch _ {}; print("o")
    print("# 3"); do { let l = R("l"); _ = try R("b").t(true); see(l) } catch _ { print("in") }; print("o")
    print("# 4"); do { _ = try R("c").t(true) } catch _ where ask("where") { print("in") } catch {}; print("o")
    print("# 5"); do { _ = try R("d").t(true) } catch is E { print("is") } catch _ {}; print("o")
    print("# 6"); do { do { _ = try R("e").t(true) } catch is N { print("n") } } catch _ { print("outer") }; print("o")
    print("# 7"); do { _ = try R("f").t(false); _ = try R("g").t(true) } catch _ { print("in") }; print("o")
    print("# 8"); do { do { _ = try R("h").t(true) } catch { print("re"); throw error } } catch _ { print("outer") }; print("o")
    print("# 9"); do { _ = try R("i").t(true) } catch let _ { print("let _") }; print("o")
    print("# 11"); var x = 0; do { let l = R("l"); defer { print("d2", x) }; x = 1; let m = R("m"); try R("k").v(true); see(l); see(m) } catch _ { print("in") }; print("o")
    print("# 12"); var b = Big(a: R("n"), b: R("p")); try? b.m(R("q")); print("o")
    print("# 15"); do throws(E) { throw E(r: R("ty")) } catch _ { print("in") }; print("o")
    print("# 16"); do throws(E) { let l = R("l"); see(l); throw E(r: R("ty")) } catch _ { print("in") }; print("o")
    print("# 17"); for i in 0..<2 { do { _ = try R("s\(i)").t(true) } catch _ { continue } }
    print("# 18"); do { if try R("u").t(true).n == "" { print("no") } } catch _ {}; print("o")
    print("# 19"); do { throw NE(domain: "d", code: 1) } catch _ { print("in") }
    print("# 20"); do { let l = R("w"); throw N.b(l) } catch _ { print("in") }; print("o")
    print("# 21"); do { let z = try? R("y").t(true); print(z == nil); try R("x").v(true) } catch _ where false {} catch { print("last") }; print("o")
    rest(); print("end")
}
private func rest() { let s = DispatchSemaphore(value: 0); Task.detached { await rest2(); s.signal() }; s.wait() }
private func rest2() async { print("# 22"); _ = try? await R("aa").a(true); print("o")
    print("# 23"); do { _ = try await R("bb").a(true) } catch _ {}; print("o")
    print("# 24"); do { _ = try await R("cc").a(true) } catch { print("in") }; print("o")
    print("# 25"); async let q = R("al").a(true); _ = try? await q; print("o") }
