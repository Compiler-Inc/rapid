import Foundation
final class Box { var n = 0 }
@globalActor actor G { static let shared = G() }
@MainActor func ui() {}
class B0 { func go() {}; func am() async {}; var p: Int { 1 }; init() {}; func ab(_ b: Box) async {}; func ar() async -> Box { Box() }; func ag(_ i: Int) async {} }
@MainActor class E8: B0 { override func go() { ui() }; override var p: Int { ui(); return 2 }; override init() { ui() } }
@MainActor class E8a: B0 { override func am() async { ui() } }
@MainActor class N1: NSObject { override init() { ui() }; override var description: String { ui(); return "" } }
@MainActor class N2: NSObject { var v = 1; override init() { v = 2; super.init() }; func f() {} }
@MainActor class N3: NSObject { var v = Box(); override init() { super.init(); f(); v.n = 1 }; func f() {} }
extension B0 { @MainActor func ext() {} }
class O1: B0 { @MainActor override func ab(_ b: Box) async {}; @MainActor override func ar() async -> Box { Box() }; @MainActor override func ag(_ i: Int) async {} }
@MainActor class M0 { func ab(_ b: Box) async {}; func ar() async -> Box { Box() }; func ag(_ i: Int) async {}; func sy(_ b: Box) {} }
class O2: M0 { nonisolated override func ab(_ b: Box) async {}; nonisolated override func ar() async -> Box { Box() }; nonisolated override func ag(_ i: Int) async {}; nonisolated override func sy(_ b: Box) {} }
class O3: M0 { @G override func ab(_ b: Box) async {}; @G override func ar() async -> Box { Box() } }
struct S1: Sendable { nonisolated var n = 1; nonisolated let b = Box() }
final class C1: Sendable { nonisolated let b = Box(); nonisolated let i = 1 }
@propertyWrapper struct W<T> { var wrappedValue: T }
@MainActor class P1 { @W nonisolated var n = 1; nonisolated var o: Int = 1 { didSet {} } }
@MainActor struct P2 { @W nonisolated var n = 1; nonisolated var o: Int = 1 { didSet {} }; nonisolated var a: [Int] = [], c: [Box] = []; nonisolated lazy var l = 1 }
@MainActor enum P3 { nonisolated static let a = 1; nonisolated static var c: Int { 1 } }
struct P4 { nonisolated static var n = 1; nonisolated static let b = Box() }
class P5 { nonisolated static let b = Box(); nonisolated let c = Box(); nonisolated var d = Box() }
func l1() { nonisolated let a = 1; nonisolated var b = 1; b += 1; nonisolated let c = Box(); _ = (a, b, c) }
@MainActor nonisolated class Q1 {}
@G @MainActor class Q2 { @MainActor @G var x: Int { 1 }; @G nonisolated var y: Int { 1 }; @MainActor nonisolated let z = 1; @MainActor nonisolated init() {} }
actor Q3 { @MainActor nonisolated func f() {}; nonisolated init() {} }
@MainActor nonisolated(unsafe) var q4 = 1
func q5(_ a: isolated Q3, _ b: isolated Q3) {}
@MainActor func q6(_ a: isolated Q3) {}
nonisolated func q7(_ a: isolated Q3) {}
nonisolated func q8(_ a: isolated Int) {}
@G extension Q3 { func g() {} }
@MainActor actor Q9 {}
class R1: E8 { override func go() {} }
@MainActor class R2: E8 { override func go() {} }
nonisolated class R3: M0 { func z() {} }
final class R4: M0 { nonisolated func z() {} }
class R5: O1 { override func ab(_ b: Box) async {} }
struct T1 { @Sendable static func f() {}; @Sendable mutating func g() {} }
class T2 { @Sendable static func f() {}; @Sendable class func g() {}; @Sendable convenience init(a: Int) { self.init() }; init() {} }
@MainActor class T3 { @Sendable func f() {}; @Sendable func g() async {}; @Sendable nonisolated func h() {} }
struct T4<T> { let t: T; @Sendable func f() {} }
extension Array { @Sendable func zf() {} }
protocol T5 { @Sendable func f() }
protocol T6: Sendable { @Sendable func f() }
@MainActor @Sendable func t7() {}
class U1 { nonisolated static var n = 1; nonisolated static let b = Box() }
class U2 { func ab(_ b: sending Box) async {}; func ar() async -> sending Box { Box() }; func af(_ f: @Sendable () -> Void) async {}; func as2(_ s: String, _ b: Box?) async -> [Box] { [] } }
class U3: U2 { @MainActor override func ab(_ b: sending Box) async {}; @MainActor override func ar() async -> sending Box { Box() }; @MainActor override func af(_ f: @Sendable () -> Void) async {}; @MainActor override func as2(_ s: String, _ b: Box?) async -> [Box] { [] } }
@MainActor class U4: U2 { override func ar() async -> sending Box { Box() } }
@MainActor class U5: M0 { override func ab(_ b: Box) async {}; override func ag(_ i: Int) async {} }
@MainActor class U6: B0 { override func ab(_ b: Box) async {}; override func ag(_ i: Int) async {} }
func u7(_ e: E8, _ m: U6) { e.go(); _ = e.p; m.go() }
func u8(_ m: U6, _ n: N2) async { await m.ag(1); await m.am(); _ = await n.v }
struct U9 { nonisolated func f() {}; @G nonisolated(unsafe) var u = 1 }
func ua(_ a: isolated Q3?) {}
func ub<T: Actor>(_ a: isolated T) {}
func uc(_ a: isolated (any Actor)?, _ b: Int) {}
func ud<T>(_ a: isolated T) {}
