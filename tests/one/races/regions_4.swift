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
@MainActor func y01(_ a: A) async { let b = Box(); let f = { @MainActor in mainSync(b) }; f(); await a.take(b) }
@MainActor func y02(_ a: A) async { let b = Box(); onMain { mainSync(b) }; await a.take(b) }
@MainActor func y03(_ a: A) async { let b = Box(); onMain { mainSync(b) }; mainSync(b) }
func y04(_ a: A) async { let b = Box(); runM { mainSync(b) }; use(b) }
func y05(_ a: A) async { let b = Box(); runM { mainSync(b) } }
func y06(_ b: Box) async { runM { mainSync(b) } }
func y07(_ b: Box) async { runMS { mainSync(b) } }
func y08() async { let b = Box(); runMS { mainSync(b) }; use(b) }
@MainActor func y09(_ b: Box) { runMS { mainSync(b) } }
@MainActor func y0b(_ a: A) async { let b = Box(); let f = { mainSync(b) }; await a.take(b) }
@MainActor func y0c(_ a: A) async { let b = Box(); let f = { mainSync(b) }; await a.take(b); f() }
func y0d(_ a: A) async { let b = Box(); let f = { @MainActor in mainSync(b) }; await f(); use(b) }
func y24(_ a: A) async { let b = Box(); await withTaskGroup(of: Void.self) { g in g.addTask { use(b) } } }
func z01(_ a: A, _ c: () -> Bool) async { var v = Box(); let w = Box(); while c() { if c() { let x = v; use(x) }; if c() { await a.take(v); use(w); return }; link(v, w); v = Box() } }
func z02(_ a: A, _ c: () -> Bool) async { let p = Box(), q = Box(), x = Box(); if c() { link(p, x) } else { link(q, x) }; await a.take(p); use(q) }
func z03(_ a: A, _ c: () -> Bool) async { var v = Box(); let w = Box(); while c() { if c() { await a.take(v); use(w); return }; link(v, w); v = Box() } }
@MainActor func y30(_ a: A) async { let b = Box(); let f = { use(b) }; f(); await a.take(b) }
@MainActor func y31(_ a: A) async { let b = Box(); onMain { use(b) }; await useA(b) }
@MainActor func y32(_ a: A, _ f: @escaping @MainActor (Box) -> Void) async { let b = Box(); f(b); await useA(b) }
@MainActor func y33(_ a: A, _ f: @escaping (Box) -> Void) async { let b = Box(); f(b); await useA(b) }
@MainActor func y34(_ f: @escaping () -> Void) async { await useFF(f) }
func useFF(_ f: @escaping () -> Void) async {}
@MainActor func y35() async { let b = Box(); Task { mainSync(b) }; await useA(b) }
@MainActor func y36() async { let b = Box(); let t = Task { mainSync(b); return 1 }; _ = await t.value; await useA(b) }
func y37(_ a: A) async { let b = Box(); let f = { @MainActor in mainSync(b) }; await a.take(b); await f() }
func y38() -> sending Box { let b = Box(); runM { mainSync(b) }; return b }
extension A { func y39() { let b = Box(); let f = { self.take(b) }; f(); snd(b) }; func y3a() { let b = Box(); let f = { use(b) }; f(); snd(b) }; func y3b(_ b: Box) { Task { self.take(b) } }; func y3c() async { let f = { print(1) }; await useFF(f) }; func y3d() async { let f = { print(self) }; await useFF(f) } }
