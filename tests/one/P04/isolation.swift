protocol Qa { func f() }
protocol AQ { associatedtype X: Qa }
protocol AH { associatedtype X: Qa; func h() }
@MainActor struct A2: Qa { func f() {} }
@MainActor struct A3: AQ { typealias X = A2 }
nonisolated struct A4: AQ { typealias X = N }
nonisolated struct N: Qa { func f() {} }
@MainActor struct A5: AH { typealias X = N; func h() {} }
protocol Z { func z1(); func z2() }
extension Z { func z2() {} }
struct A6 {}
extension A6: Z { @MainActor func z1() {} }
@MainActor struct A7 { }
extension A7: Z { nonisolated func z1() {} }
@MainActor protocol MM { associatedtype X; func f() }
@MainActor struct A8<T: Qa>: Qa { func f() {} }
@MainActor protocol MP { func f() }
nonisolated protocol P { func f() }
nonisolated protocol Q: P { func g() }
nonisolated protocol R: Sendable { func f() }
nonisolated protocol D { func f(); func g() }
nonisolated extension D { func g() {} }
@MainActor struct G2: nonisolated Q { nonisolated func f() {}; nonisolated func g() {} }
@MainActor struct G5: D { nonisolated func f() {} }
nonisolated struct G8: P { func f() {} }
@MainActor struct G9: @preconcurrency P { func f() {} }
struct B7 {}
@MainActor extension B7: P { }; extension B7 { @MainActor func f() {} }
extension B7: @MainActor D {}
@MainActor struct B9: Error { }
@MainActor struct C3: CustomStringConvertible { var description: String { "" } }
protocol AP { func f() async }
protocol V { var v: Int { get } }
protocol T { associatedtype X }
@MainActor struct I1: Pz { func f() {} }
@MainActor struct I2: Qz {}
@MainActor struct I3: MP { func f() {} }
@MainActor struct I4: AP { func f() async {} }
@MainActor struct I5: Pz { nonisolated func f() {} }
@MainActor struct I6: V { let v = 1 }
@MainActor class I7: Pz { func f() {} }
nonisolated struct I8: Pz { func f() {} }
struct I9: Pz { func f() {} }
@MainActor struct Ie {}
extension Ie: Pz { func f() {} }
@MainActor struct If: nonisolated Pz { nonisolated func f() {} }
@MainActor struct Ih: T { typealias X = Int }
struct Il: @MainActor Pz { @MainActor func f() {} }
@MainActor struct Ip: @preconcurrency Pz { func f() {} }
@MainActor struct Iq: MT { nonisolated func f() {} }
protocol Pz { func f() }
protocol Qz {}
protocol MT: SendableMetatype { func f() }
