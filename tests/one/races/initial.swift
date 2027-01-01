import Foundation
final class Box { var n = 0 }
@globalActor actor G { static let shared = G() }
final class C1: Sendable { lazy var i = 1 }
final class C2: Sendable { lazy var b = Box() }
final class C3: Sendable { lazy var i = 1; lazy var b = Box() }
final class C4: Sendable { lazy var b = Box(); lazy var c = Box() }
final class C5: Sendable { var a = 1; lazy var b = 2; var c = 3 }
final class C6: Sendable { var a = 1; var c = 3 }
struct C7: Sendable { lazy var b = Box(); lazy var i = 1; lazy var c = Box() }
@MainActor class M0 { var v = 1 }
nonisolated class R1: M0 {}
nonisolated final class R2: M0 { var x = 1; let b = Box() }
nonisolated final class R3: M0 { let y = 1 }
@MainActor class M1: M0 {}
nonisolated final class R4: M1 { let b = Box() }
class B0 { init() {}; init(a: Int) {} }
@MainActor class I1: B0 { override init() { super.init() } }
class I2: B0 { @MainActor override init() { super.init() } }
class I3: NSObject { @MainActor override init() { super.init() } }
class I4: Formatter { @MainActor override init() { super.init() }; required init?(coder: NSCoder) { super.init(coder: coder) } }
class I5: Operation { @MainActor override init() { super.init() } }
class I6: Thread { @MainActor override init() { super.init() } }
class I7: NSObject { @MainActor override func copy() -> Any { 1 }; @MainActor override var hash: Int { 1 } }
class I8: B0 { @MainActor convenience override init(a: Int) { self.init() }; override init() { super.init() } }
protocol QA { init(); func f() }
@MainActor protocol QB { func f() }
struct W1: QB { func f() {} }
extension W1 { @MainActor nonisolated func g() {} }
extension M0 { @MainActor @G func h() {}; nonisolated var z: Int { 1 }; @Sendable func k() {} }
func p1(_ a: isolated Box) {}
func p2(_ a: isolated Box?) {}
func p3(_ a: isolated (any Actor)?) {}
func p4<T: Actor>(_ a: isolated T) {}
func p5<T: Actor>(_ a: isolated T?) {}
func p6(_ a: isolated G) {}
func p7(_ a: isolated any Pr) {}
protocol Pr {}
protocol PrA: Actor {}
func p8(_ a: isolated any PrA) {}
func p9(_ a: isolated MainActor) {}
extension Actor { func p10(_ a: isolated Self) {} }
