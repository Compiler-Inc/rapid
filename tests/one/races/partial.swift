final class Box { var n = 0 }
@globalActor actor G { static let shared = G() }
actor A { var st = Box(); func take(_ b: Box) {}; func wait() async {}; nonisolated func free() {}; static func st() {}; func u1() { let f = take; f(Box()); let g = self.take; g(Box()) }; func u2() async { let f = wait; await f() }; func u3(_ o: A) { let f = o.take; _ = f }; func u4() { run(take2); runS(take2); runE(take2) }; func take2() {}; nonisolated func u5() { let f = take; _ = f; let g = wait; _ = g } }
func run(_ f: () -> Void) {}
func runE(_ f: @escaping () -> Void) {}
func runS(_ f: @escaping @Sendable () -> Void) {}
func runA(_ f: @escaping @Sendable () async -> Void) {}
func v1(_ a: A) { let f = a.take; let g = a.wait; let h = a.free; let i = A.st; _ = (f, g, h, i) }
func v2(_ a: A) async { let f = a.take; let g = a.wait; _ = (f, g); runA(a.wait); runA(a.take2) }
func v3(_ a: isolated A) { let f = a.take; f(Box()); run(a.take2) }
func v4() { let f = A.take; _ = f }
@MainActor func ui() {}
@MainActor func uib(_ b: Box) {}
@MainActor func uir() -> Box { Box() }
@MainActor final class M { func go() {}; var v = 1; func ago() async {} }
func w1() { run(ui) }
func w2() { runS(ui) }
func w3() { runA(ui) }
@MainActor func w4() { run(ui); runE(ui) }
@MainActor func w5(_ m: M) { run(m.go); runS(m.go); runA(m.go); runA(m.ago) }
func w6(_ f: @escaping @MainActor () -> Void) { run(f) }
func w7(_ f: @escaping @MainActor () -> Void) { let g: @MainActor () -> Void = f; let h: @G () -> Void = f; _ = (g, h) }
func w8(_ f: @escaping @MainActor (Box) -> Void) { let g: (Box) async -> Void = f; _ = g }
func w9(_ f: @escaping @MainActor () -> Box) { let g: () async -> Box = f; _ = g }
func wa(_ f: @escaping (Box) async -> Void) { let g: @MainActor (Box) async -> Void = f; _ = g }
func wb(_ f: @escaping (Box) async -> Void) { let g: @Sendable (Box) async -> Void = f; _ = g }
func wc(_ f: @escaping () async -> Box) { let g: @MainActor () async -> Box = f; _ = g }
func wd(_ f: @escaping @isolated(any) (Box) -> Void) { let g: (Box) async -> Void = f; _ = g }
func we(_ f: @escaping @Sendable () -> Void) { let g: () -> Void = f; g(); let h: @isolated(any) () -> Void = f; _ = h }
func wf(_ f: @escaping () -> Void) { let h: @isolated(any) () -> Void = f; _ = h; let i: @MainActor () -> Void = f; _ = i }
func wg() { let f = { print(1) }; runS(f); var g: () -> Void = { }; runS(g); g = {}; let h: () -> Void = { [1].forEach { _ in } }; runS(h) }
func wh() { let f = { (b: Box) in }; let g: @Sendable (Box) -> Void = f; _ = g }
struct S { var f: () -> Void; static func st() {}; func me() {} }
func wi(_ s: S) { runS(s.f); runS(S.st); runS(s.me); runS(S.init(f: {}).me) }
struct SS: Sendable { func me() {}; static func st() {} }
func wj(_ s: SS) { runS(s.me); runS(SS.st); runS(wk); let f = SS.me; _ = f as @Sendable (SS) -> () -> Void }
func wk() {}
func wl(_ f: (@escaping () -> Void), _ g: Bool) { runS(f) }
func wm(_ b: Box) { runS { [f = { print(b) }] in f() } }
func wn(_ fs: [() -> Void]) { let gs: [@Sendable () -> Void] = fs; _ = gs; fs.forEach { runS($0) }; for f in fs { runS(f) } }
