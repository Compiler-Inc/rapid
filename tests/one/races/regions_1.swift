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
func t01(_ a: A) async { let b = Box(); await a.take(b); _ = b }
func t02(_ a: A) async { let b = Box(); await a.take(b); let c = b; _ = c }
func t03(_ a: A) async { let b = Box(); await a.take(b); let c = b; use(c) }
func t04(_ a: A) async { let b = Box(); await a.take(b); _ = b.n }
func t05(_ a: A) async { let b = Box(); await a.take(b); _ = b.k }
func t06(_ a: A) async { var p = P(); await a.takeP(p); p.i = 1 }
func t07(_ a: A) async { var p = P(); await a.takeP(p); p = P(); use(p.a) }
func t08(_ a: A) async { var p = P(); await a.take(p.a); p.a = Box(); use(p.a) }
func t09(_ a: A) async { let p = P(); await a.take(p.a); print(p.i) }
func t10(_ a: A) async { let p = P(); await a.takeI(p.i); use(p.a) }
func t11(_ a: A) async { let b = mk(); await a.take(b) }
func t12(_ a: A) async { let b = mks(); await a.take(b) }
func t13(_ a: A) async { let b = Box(); let c = Box(b); await a.take(c); use(b) }
func t14(_ a: A) async { let b = Box(); b.next = Box(); await a.take(b.next!); use(b) }
func t15(_ a: A) async { let b = Box(); let c = await a.ret(b); use(c) }
func t16(_ a: A) async { let c = await a.mk(); await a.take(c); use(c) }
func t17(_ a: A) async { let b = Box(); await a.two(b, b) }
func t18(_ a: A) async { let b = Box(); snd(b); snd(b) }
func t19(_ a: A, _ b: sending Box) async { await a.take(b) }
func t20(_ a: A, _ b: sending Box) async { await a.take(b); use(b) }
func t21(_ a: A, _ b: sending Box, _ c: Box) async { link(b, c); await a.take(b) }
func t22(_ a: A) async { let b = Box(); let e = E.a(b); if case .a(let x) = e { await a.take(x) }; use(b) }
func t23(_ a: A) async { let b = Box(); let q: any Pr = b; await a.take(b); q.q() }
func t24(_ a: A) async { let b = Box(); let q: Any = b; await a.anyT(q); use(b) }
func t25(_ a: A) async { let b = Box(); let f = { use(b) }; await a.take(b); f() }
func t26(_ a: A) async { let b = Box(); do { let f = { use(b) }; f() }; await a.take(b) }
func t27(_ a: A) async { var b = Box(); let f = { b = Box() }; f(); await a.take(b) }
func t28(_ a: A) async { var b = Box(); let f = { b = Box() }; await a.take(b); f() }
func t29(_ a: A) async { var b = Box(); io(&b); await a.take(b); io(&b) }
func t30(_ a: A) async { await a.take(gu) }
func t31(_ a: A) async { await mainTake(gu); use(gu) }
@MainActor func t32(_ a: A) async { await a.take(gm) }
@MainActor func t33(_ a: A) async { let b = gm; await a.take(b) }
@MainActor func t34(_ a: A) async { let b = Box(); gm = b; await a.take(b) }
@MainActor func t35(_ a: A) async { let b = Box(); mainSync(b); await a.take(b) }
@MainActor func t36(_ a: A) async { let b = Box(); use(b); await a.take(b) }
@MainActor func t37(_ a: A) async { let b = Box(); mainSend(b); mainSync(b) }
@MainActor func t38(_ a: A) async { let b = Box(); await useA(b); mainSync(b) }
@MainActor func t39(_ b: Box) async { await useA(b) }
@MainActor func t40(_ a: A) async { let b = mk(); await a.take(b) }
extension A {
  func u1() async { await take(st); use(st) }
  func u2() async { await useA(st) }
  func u3(_ b: Box) async { await useA(b) }
  func u4() async { let b = Box(); st = b; await mainTake(b) }
  func u5() async { let b = Box(); take(b); await mainTake(b) }
  func u6(_ o: A) async { let b = Box(); await o.take(b); use(b) }
  func u7(_ o: A) async { await o.take(st) }
  func u8() { let b = Box(); snd(b); Task { self.take(Box()) } }
  func u9() { let b = Box(); Task { self.take(b) }; use(b) }
  func ua() { let b = Box(); Task { @MainActor in mainSync(b) }; use(b) }
  func ub() { Task { use(st) } }
  func uc() { let b = st; Task.detached { use(b) } }
  func ud() -> sending Box { let b = Box(); return b }
  func ue() -> sending Box { let b = Box(); st = b; return b }
  func uf() { snd(st) }
}
