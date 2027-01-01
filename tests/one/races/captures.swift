final class Box { var n = 0; var next: Box?; let k = 1; init() {} ; init(_ b: Box) { next = b }; func m() {}; func am() async {} }
final class SBox: Sendable { let k = 1 }
struct P { var a = Box(); var b = Box(); var i = 0 }
struct G<T> { var v: T }
enum E { case a(Box), b }
protocol Pr { func q() }
extension Box: Pr { func q() {} }
actor A { var st = Box(); let lt = SBox(); func take(_ b: Box) {}; func takeI(_ i: Int) {}; func takeP(_ p: P) {}; func ret(_ b: Box) -> Box { b }; func mk() -> sending Box { Box() }; func two(_ a: Box, _ b: Box) {}; func takeF(_ f: () -> Void) {}; func gen<T>(_ t: T) {}; func opt(_ b: Box?) {}; func anyT(_ a: Any) {} }
@MainActor func mainTake(_ b: Box) async {}
@MainActor func mainSync(_ b: Box) {}
@MainActor func mainSend(_ b: sending Box) {}
func snd(_ b: sending Box) {}
func use(_ b: Box) {}
func useA(_ b: Box) async {}
func link(_ a: Box, _ b: Box) {}
func mk() -> Box { Box() }
func mks() -> sending Box { Box() }
func io(_ b: inout Box) {}
nonisolated(unsafe) var gu = Box()
@MainActor var gm = Box()
func linkA(_ a: Box, _ b: Box) async {}
@MainActor func mainLink(_ a: Box, _ b: Box) {}
@MainActor final class M { var b = Box(); let c = Box(); nonisolated(unsafe) var u = Box(); func got() -> Box { b }; nonisolated func free(_ b: Box) {} }
struct NC { nonisolated(unsafe) var b = Box(); var c = Box() }
func esc(_ f: @escaping () -> Void) {}
func sesc(_ f: sending @escaping () -> Void) {}
func noesc(_ f: () -> Void) {}
func thr(_ b: Box) throws {}
func reg(_ a: A, _ x: () async -> Void) async {}
@MainActor func onMain(_ f: @escaping @MainActor () -> Void) {}
func runM(_ f: @escaping @MainActor () -> Void) {}
func runMS(_ f: @escaping @MainActor @Sendable () -> Void) {}
func runS(_ f: @escaping @Sendable () -> Void) {}
// see regions_4
// see regions_4
// see regions_4
// see regions_4
// see regions_4
// see regions_4
// see regions_4
// see regions_4
// see regions_4
// see regions_4
// see regions_4
// see regions_4
// see regions_4
func y0e() { let b = Box(); runS { [b] in use(b) } }
func y0f() { let b = Box(); runS { [n = b.n] in print(n) } }
func y10() { let b = Box(); runS { [weak b] in print(b as Any) } }
func y11() { let b = Box(); runS { [unowned b] in use(b) } }
func y12() { let b = Box(); runS { [unowned(unsafe) b] in use(b) } }
func y13() { nonisolated(unsafe) let b = Box(); runS { use(b) } }
func y14() { nonisolated(unsafe) var b = Box(); runS { b = Box() } }
func y15() { var b = SBox(); runS { print(b) }; b = SBox() }
func y16() { var b = SBox(); b = SBox(); runS { [b] in print(b) } }
func y17<T>(_ t: T.Type) { runS { print(T.self) } }
func y18<T: Pr>(_ t: T.Type) { runS { print(T.self) } }
func y19() { let b: Box; b = Box(); runS { use(b); use(b) } }
func y1a() { let b = Box(); runS { runS { use(b) } } }
func y1b() { let b = Box(); runS { let f = { use(b) }; f() } }
func y1c(_ n: inout Int, _ g: @Sendable () -> Void) { runSN { print(n) }; n = 1 }
func runSN(_ f: @Sendable () -> Void) {}
struct YS { var n = 0; var b = Box(); mutating func a() { runSN { print(n) }; runSN { n = 1 } }; func b1() { runS { print(n) }; runS { use(b) } } }
extension Box { func ya() { runS { self.n += 1 }; runS { [self] in n += 1 }; runS { [weak self] in self?.n = 1 }; runM { self.n += 1 } } }
@MainActor final class YV { var n = 0; func a() { runS { print(self) }; runS { [weak self] in Task { @MainActor in self?.n += 1 } }; Task { self.n += 1 }; Task.detached { await self.a() } }; nonisolated func c() { Task { @MainActor in n += 1 } } }
func y1d(_ b: Box) { func g() { use(b) }; g(); runS(g); Task { g() } }
func y1e(_ b: Box) { @Sendable func g() { use(b) }; runS(g) }
func y1f(_ f: @escaping (Int) -> Void) { runS { f(1) } }
func y20(_ f: @escaping @Sendable (Int) -> Void) { runS { f(1) } }
func y21() { let b = Box(), t = (b, 1); runS { print(t.1) }; runS { print(t) } }
func y22(_ x: Any, _ k: KeyPath<Box, Int>, _ e: any Error, _ s: any Sendable) { runS { print(x) }; runS { print(k) }; runS { print(e, s) } }
func y23() { let b = Box(); let f: @Sendable () -> Void = { use(b) }; f() }
// see regions_4
func y25(_ a: A) { let b = Box(); let f = { () -> Void in use(b) }; runS(f) }
func y26() { let f = { print(1) }; runS(f); let g: () -> Void = { print(1) }; runS(g) }
func yau(_ f: @autoclosure @Sendable () -> Int) {}
func y27(_ b: Box) { yau(b.n); yau(1) }
func y28(_ a: A) { let f = a.take; let g = use; runS { g(Box()) }; Task { await a.take(Box()) } }
// see regions_4
// see regions_4
// see regions_4
