// Inits that run outside of the actor that a property belongs to, written ones and those that nobody wrote.
final class Box { var n = 0 }
@globalActor actor Other { static let shared = Other() }
@MainActor func make() -> Int { 1 }
@Other func makeThere() -> Int { 1 }
@MainActor final class OnMain { static let s = OnMain(); init() {} }
@MainActor final class Free { nonisolated init() {} }
@MainActor final class Plain {}
@MainActor final class Holds { var b = Box() }
@MainActor final class Makes { var b = make() }
@MainActor final class Deep { var b = Makes() }

final class A1 { @MainActor var b = Box() }
struct A2 { @MainActor var b = Box() }
final class A3 { @MainActor var b = make() }
struct A4 { @MainActor var b: Box }
struct A5 { var a = 1; @MainActor var b = Box(); @MainActor var c: Box? = nil }
@Other struct A6 { @MainActor var b = Box(); var c = Box() }
struct A7 { @MainActor var b: Box?; var x = 1 }
struct A8 { @MainActor let b = Box() }
final class A9 { @MainActor lazy var b = Box() }
final class A10 { @MainActor var b: () -> Void = {} }
final class A11 { @MainActor var b: [Box] = [] }
struct A12 { @MainActor var b = Box() }
extension A12 { init(x: Int) { self.init() } }
class A13 { @MainActor var b = Box(); convenience init(x: Int) { self.init() } }
struct A14 { @MainActor var v = OnMain() }
struct A15 { @MainActor var v = OnMain.s }
struct A16 { @MainActor var a = make(); @Other var b = makeThere() }
struct A17 { @MainActor private var b = Box() }
@MainActor struct A18 { struct C { @MainActor var b = Box() } }
struct A19<T> { @MainActor var b: T }
struct A20 { @MainActor var v = Holds() }
struct A21 { @MainActor var v = Deep() }

// These are right.
final class B1: Sendable { @MainActor var b = 0; let n = 1 }
final class B2 { @MainActor var b = Box(); init() {} }
@MainActor final class B3 { var b = Box() }
struct B4 { @MainActor var b = make(); init() { b = 2 } }
final class B5 { @MainActor var b = Box(); @MainActor init() {} }
struct B6 { @MainActor static var b = make() }
struct B7 { @MainActor var v = Free() }
struct B8 { @MainActor var v = Plain() }
struct B9 { @MainActor var v: @MainActor () -> Int = { make() } }
struct B10<T: Sendable> { @MainActor var b: T; init(b: T) { self.b = b } }
struct B11<T: Sendable> { @MainActor var b: T }
class B12 { init(x: Int) {} }
class B13: B12 { @MainActor var b = Box() }
actor B14 { @MainActor var b = Box() }
struct B15 { @MainActor var b: Box { Box() }; var c = 1 }

final class C1: Sendable { @MainActor var b: Box; init(b: sending Box) { self.b = b } }
class C2 { @MainActor var b = Box(); init(x: Int) { print(b) } }
class C3 { @MainActor var b = Box(); init(x: Int) { b.n = 1 } }
class C4 { @MainActor var b: Box; init() async { b = Box() } }
struct C5 { @MainActor let b: Box; init(b: Box) { self.b = b } }
struct C6 { @MainActor var b: Box?; init() { b = nil } }
struct C7<T> { @MainActor var b: T; init(b: T) { self.b = b } }
@MainActor class C8 { var b: Box; nonisolated init(b: Box) { self.b = b } }
@MainActor struct C9 { let b: Box; nonisolated init(b: Box) { self.b = b } }
@MainActor class C10 { weak var b: Box?; nonisolated init() { b = nil } }
final class C11 { @MainActor var b: Box; @Other init() { b = Box() } }

// These are right.
final class D1 { @MainActor var b: Int; init(b: Int) { self.b = b } }
class D2 { @MainActor var b = 1; init(x: Int) { print(b) } }
class D3 { @MainActor var b = Box(); init(x: Int) {}; deinit { print(b) } }
struct D4 { @MainActor var b: Box; @MainActor init(b: Box) { self.b = b }; @MainActor init() { self.init(b: Box()); b = Box() } }
@MainActor class D5 { var b: Plain; nonisolated init(b: Plain) { self.b = b } }
@MainActor class D6 { var b: Box?; nonisolated init() {} }
actor D7 { var b: Box; init(b: Box) { self.b = b }; init(c: Box) async { self.b = c } }
