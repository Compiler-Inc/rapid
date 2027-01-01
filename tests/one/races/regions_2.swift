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
@MainActor func v01(_ a: A) async { let b = Box(); let c = Box(); await linkA(b, c); await a.take(b); mainSync(c) }
@MainActor func v02(_ a: A) async { let b = Box(); mainSend(b); await a.take(b) }
@MainActor func v03(_ a: A) async { let b = Box(); await useA(b); await a.take(b) }
@MainActor func v04(_ a: A) async { let b = Box(); snd(b); mainSync(b) }
@MainActor func v05(_ m: M) async { let b = m.got(); await useA(b) }
@MainActor func v06(_ a: A, _ m: M) async { await a.take(m.u); await a.take(m.c) }
func v07(_ a: A, _ m: M) async { let b = Box(); m.free(b); await a.take(b) }
func v08(_ a: A) async { let b = Box(); esc { use(b) }; await a.take(b) }
func v09(_ a: A) async { let b = Box(); noesc { use(b) }; await a.take(b) }
func v10(_ a: A) async { let b = Box(); sesc { use(b) }; use(b) }
func v11(_ b: Box) { sesc { use(b) } }
func v12(_ a: A) async { let b = Box(); do { try thr(b) } catch { use(b) }; await a.take(b) }
func v13(_ a: A, _ c: Bool) async { let b = Box(); let d = Box(); let e = c ? b : d; await a.take(e); use(d) }
func v14(_ a: A, _ c: Bool) async { var b = Box(); if c { b = Box() }; await a.take(b); if c { b = Box() }; use(b) }
func v15(_ c: Bool, _ p: Box) -> sending Box { if c { return p }; return Box() }
func v16(_ c: Bool, _ p: Box) -> sending Box { if c { return Box() }; let q = p; return q }
func v17(_ b: inout sending Box) { snd(b) }
func v18(_ b: inout sending Box) { snd(b); b = Box() }
func v19(_ b: inout Box) { snd(b) }
func v20(_ a: A) async { let b = Box(); async let x: Void = useA(b); await x; use(b) }
func v21(_ a: A) async { let b = Box(); async let x: Void = useA(b); use(b); await x }
func v22(_ a: A) async { let b = Box(); async let x: Void = useA(b); async let y: Void = useA(b); await x; await y }
func v23(_ b: Box) async { async let x: Void = useA(b); await x }
func v24(_ a: A) async { let b = Box(); Task { await a.take(b) } }
func v25(_ a: A) async { let b = Box(); Task { await a.take(b); use(b) } }
func v26(_ a: A) async { let b = Box(); Task { snd(b) } }
func v27(_ a: A) async { var b = Box(); Task { b = Box() }; b = Box() }
func v28(_ a: A) async { var i = 0; Task { i += 1 }; i = 2 }
func v29(_ a: A) async { var i = 0; Task { i += 1 } }
func v30(_ a: A) async { let i = 0; Task { print(i) }; print(i) }
func v31(_ s: NC, _ a: A) async { await a.take(s.b) }
func v32(_ a: A) async { let s = NC(); await a.take(s.b); use(s.c) }
func v33(_ a: A) async { let b = [Box()]; for x in b { await a.take(x) } }
func v34(_ a: A) async { for _ in 0..<3 { let b = Box(); await a.take(b) } }
func v35(_ a: A) async { var bs: [Box] = []; bs.append(Box()); await a.take(bs[0]); bs[0] = Box() }
func v36<T>(_ a: A, _ t: T) async { let u = G(v: t); await a.gen(u) }
func v37<T: Sendable>(_ a: A, _ t: T) async { let u = G(v: t); await a.gen(u); _ = u }
func v38(_ a: A) async { let b = Box(); let t = (b, 1); await a.gen(t); use(b) }
func v39(_ a: A) async { let b = Box(); await a.takeF { use(b) }; use(b) }
func v40(_ a: A, _ f: () -> Void) async { await a.takeF(f) }
func v41(_ a: A) async { let b = Box(); let c = Box(); b.next = c; b.next = nil; await a.take(b); use(c) }
func v42(_ a: A) async { let b = Box(); weak var w = b; await a.take(b); _ = w }
func v43(_ a: A) async { let b = Box(); unowned let w = b; await a.take(b); _ = w.n }
func v44(_ a: A) async { let b = Box(); defer { use(b) }; await a.take(b) }
func v45(_ a: A) async { let b: Box?; b = Box(); await a.opt(b); if let b { use(b) } }
func v46(_ a: A) async { let b = Box(); await a.take(b); if b === b {} }
func v47(_ a: A) async { let b = Box(); let t = type(of: b); await a.take(b); _ = t }
func v48(_ a: A) async { let b = Box(); await a.take(b); fatalError("\(b)") }
func v49(_ a: A) async { let b = Box(); await a.take(b); let k = \Box.n; _ = b[keyPath: k] }
func v50(_ a: A) async { let b = Box(); await b.am(); await a.take(b) }
func v51(_ a: A) async { let b = Box(); let f = b.m; await a.take(b); f() }
func v52(_ a: A) async { let b = Box(); let f: @Sendable (Box) -> Void = { use($0) }; f(b); await a.take(b) }
func v53(_ a: A) async { let b = Box(); if b as Any is Int {}; let p = b as Any as? any Pr; await a.take(b); p?.q() }
func v54(_ a: A) async { let b = Box(); Task { [b] in use(b) }; Task { @MainActor in mainSync(b) } }
@MainActor func v55() { let b = Box(); Task { mainSync(b) }; mainSync(b) }
@MainActor func v56() { let b = Box(); Task.detached { use(b) }; mainSync(b) }
@MainActor func v57(_ b: Box) { Task.detached { use(b) } }
@MainActor func v58(_ b: Box) { Task { use(b); await useA(b) } }
func v59(_ a: A) async { let b = Box(); await a.take(b); let c = Box(); use(c) }
class Sub { var b: Box; init(_ x: Box) { b = x; Task { use(x) } } }
class Sub2 { var b = Box(); func f() { Task { await useA(self.b) } } }
class Sub3 { var b = Box(); init() { Task { use(self.b) } } }
func v60() async -> Box { await withTaskGroup(of: Int.self) { g in let b = Box(); g.addTask { use(b); return 1 }; use(b) }; return Box() }
func v61() async { let b = await withCheckedContinuation { (c: CheckedContinuation<Box, Never>) in let x = Box(); c.resume(returning: x) }; use(b) }
func v62(_ s: AsyncStream<Box>) async { for await b in s { use(b) } }
@MainActor func v63(_ s: AsyncStream<Box>) async { for await b in s { mainSync(b) } }
func v64(_ t: Task<Int, Never>) async -> Int { await t.value }
func v65(_ a: isolated A, _ b: Box) async { a.take(b); await useA(b) }
func v66(_ a: isolated A) async { let b = Box(); a.take(b); await mainTake(b) }
