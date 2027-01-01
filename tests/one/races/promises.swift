final class Box { var n = 0 }
final class C1: Sendable { let b = Box(); let c = Box(); var x = 1; let d = Box() }
@MainActor class M0 { var v = 1 }
nonisolated final class R2: M0 { let b = Box(); let c = Box() }
class K0 { let k = 1 }
final class K1: K0, Sendable { let b = Box(); var n = 1 }
class K2: Sendable { let b = Box(); var n = 1 }
enum K3: Sendable { case a(Box, Box), b(x: Box), c(Int, (Box, Box)) }
struct K4: Sendable { var t: (Box, Box); var o: [Box]; weak var w: Box?; unowned let u: Box; unowned(unsafe) let v: Box }
@MainActor class K5 { nonisolated func f() {} }
final class K6: K5, @unchecked Sendable { var n = 1 }
nonisolated final class K7: K5, @unchecked Sendable { var n = 1 }
nonisolated final class K8<T>: K5 { let t: T; init(_ t: T) { self.t = t } }
struct K9<T>: Sendable { let t: T; let a: [T] }
