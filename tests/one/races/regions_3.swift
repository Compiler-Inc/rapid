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
func amk() async -> Box { Box() }
func aid(_ b: Box) async -> Box { b }
@concurrent func cmk() async -> Box { Box() }
actor B { var st = Box(); init(_ b: Box) { st = b }; init(sync: Int) {}; init(a: Box) async { st = a }; func g() async -> Box { st }; func gen<T>(_ f: () async -> T) async -> T { await f() }; nonisolated func non(_ b: Box) {}; nonisolated func anon(_ b: Box) async {} }
@MainActor func w01() async { let b = await amk(); mainSync(b) }
@MainActor func w02() async { let b = Box(); let c = await aid(b); mainSync(c); mainSync(b) }
@MainActor func w03() async { let b = await cmk(); mainSync(b) }
func w04(_ b: Box) async { let c = await aid(b); use(c) }
func w05(_ b: Box) { let a = B(b); _ = a }
func w06() { let b = Box(); let a = B(b); _ = a; use(b) }
func w07(_ b: Box) async { let a = await B(a: b); _ = a }
func w08() async { let b = Box(); let a = await B(a: b); _ = a; use(b) }
func w09(_ a: B, _ b: Box) async { a.non(b); await a.anon(b) }
@MainActor func w0a(_ a: B, _ b: Box) async { a.non(b); await a.anon(b) }
func w0b(_ a: B) async { let x = await a.gen { Box() }; use(x) }
func w0c(_ a: B) async { let x = await a.gen { 1 }; print(x) }
@MainActor func w0d(_ a: A) async { var b = Box(); await withTaskGroup(of: Void.self) { g in g.addTask { print(1) } }; b = Box(); mainSync(b) }
@MainActor func w0e() async { let b = Box(); async let x = aid(b); mainSync(await x) }
func w0f() async { async let x = amk(); use(await x) }
func w11() async throws { let b = Box(); let r = Task { () throws -> Int in use(b); return 1 }; _ = try await r.value }
@MainActor func w12() async { let b = Box(); let r = Task { use(b); return 1 }; _ = await r.value; mainSync(b) }
@MainActor func w13(_ f: @escaping () -> Void) { Task { f() } }
@MainActor func w14(_ f: @escaping () async -> Void) async { await f() }
@MainActor func w15(_ f: @escaping @Sendable () async -> Box) async { mainSync(await f()) }
func w16(_ f: @escaping @MainActor (Box) -> Void) async { let b = Box(); await f(b); use(b) }
@MainActor func w17(_ f: @escaping @MainActor (Box) -> Void, _ a: A) async { let b = Box(); f(b); await a.take(b) }
actor Q { var it = [1].makeIterator(); var bx: [Box] = []; func a() async { let x = bx.first; await useA(x!) }; func b(_ s: AsyncStream<Int>) async { var i = s.makeAsyncIterator(); _ = await i.next() }; func c() async { let c = bx; bx = []; use(c[0]) }; func d(_ p: Pr) async { p.q(); await useA(Box()) }; func e() async -> Box { let b = await amk(); st = b; return b }; var st = Box(); func f() { Task { self.st = Box(); use(self.st) } }; func g() { let l = st; Task { use(l) } }; func h(_ z: Box) { Task { use(z); self.st = z } }; func i(_ z: Box) { Task { use(z) } } ; func j() { let z = Box(); Task { use(z) }; use(z) } ; func k() { let z = Box(); Task { use(z) } } }
final class W { let b = Box(); var v = Box(); @MainActor var m: Box { Box() }; @MainActor func f() async { await useA(m); await useA(b) }; func g(_ a: A) async { await a.take(b) }; func h() async { await useA(b) } }
@MainActor func x01(_ w: W) async { await w.h() }
@MainActor func x02() async { let w = W(); await w.h(); mainSync(w.v) }
@MainActor func x03(_ e: E) async { switch e { case .a(let b): await useA(b); case .b: break } }
@MainActor func x04() async { let e = E.a(Box()); switch e { case .a(let b): await useA(b); mainSync(b); case .b: break } }
@MainActor func x05(_ a: A) async { let bs = [Box(), Box()]; for b in bs { await useA(b) }; mainSync(bs[0]) }
@MainActor func x06(_ a: A) async { let bs = [Box(), Box()]; for b in bs { mainSync(b); await useA(b) } }
@MainActor func x07() async { var p = P(); p.a = Box(); await useA(p.a); mainSync(p.b) }
@MainActor func x08() async { var p = P(); io(&p.a); await useA(p.a); io(&p.a) }
@MainActor func x09(_ n: NC) async { await useA(n.b) }
@MainActor func x0a() async { let f = { print(1) }; await useF(f); f() }
@MainActor func x0b() async { let b = Box(); let f = { mainSync(b) }; await useF(f) }
@MainActor func x0c() async { let b = Box(); let f = { use(b) }; await useF(f) }
func useF(_ f: @escaping () -> Void) async { f() }
@MainActor func x0d(_ d: [String: Any]) async { await useD(d) }
func useD(_ d: [String: Any]) async {}
func x0e(_ d: [String: Any], _ a: A) async { let e = d; await useD(e) }
func x0f(_ a: A) async { do { let b = Box(); try await a.thr(b); use(b) } catch {} }
extension A { func thr(_ b: Box) throws {} ; func ex(_ b: Box) { Task { await mainTake(b) } }; func ex2() { Task { await mainTake(st) } }; func ex3() async { let b = Box(); await mainTake(b) } }
func x10(_ b: Box, _ c: Box) async { let d = Box(); d.next = b; await mainTake(d) }
func x11(_ b: Box) async { let d = Box(); b.next = d; await mainTake(d) }
func x12() async { let d = Box(); d.m(); let k = d.next; await mainTake(d); _ = k }
func x13() async { let d = Box(); let k = d.next; await mainTake(d); use(k!) }
func x14() async { let d = Box(); let k = d.n; await mainTake(d); print(k) }
