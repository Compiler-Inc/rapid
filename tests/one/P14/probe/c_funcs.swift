class Cls {}
protocol P {}
struct Hold { var s: String }
struct Gen<T> { var v: T }
struct EE: Error { var s: String }
actor Act {}
func f1(_ f: () -> Void, _ g: @escaping () -> Void) {}
func f2(_ f: (Int) -> Int, _ g: @escaping (String) -> String, _ h: (P) -> P) {}
func f3<T>(_ f: (T) -> T, _ g: @escaping (T, Int) -> [T], _ h: () -> T?) {}
func f4(_ f: (inout Int) -> Void, _ g: (inout String, Cls) -> Cls) {}
func f5(_ f: (__owned String) -> Void, _ g: (borrowing String) -> Void, _ h: (consuming Cls) -> Void) {}
func f6(_ f: () throws -> Void, _ g: () throws(EE) -> Int, _ h: () async -> Void, _ i: () async throws -> String) {}
func f7(_ f: @Sendable () -> Void, _ g: @MainActor () -> Void, _ h: @MainActor @Sendable () async -> Void) {}
func f8(_ f: @isolated(any) () -> Void, _ g: @escaping @isolated(any) @Sendable () async -> Void) {}
func f9(_ f: nonisolated(nonsending) () async -> Void, _ g: @concurrent () async -> Void) {}
func f10(_ f: (() -> Void)?, _ g: (() -> Int)??, _ h: [() -> Void], _ i: Gen<() -> Void>, _ j: Gen<() -> Void>?) {}
func f11(_ f: (Int, String) -> (Int, String), _ g: ((Int, String)) -> Void, _ h: () -> (Int, P)) {}
func f12(_ f: (@escaping () -> Int) -> Void, _ g: ((Int) -> Int) -> Int, _ h: @escaping () -> () -> String) {}
func f13(_ f: (Int.Type) -> Cls.Type, _ g: (Any.Type) -> P.Type) {}
func f14(_ f: @convention(c) (Int) -> Int, _ g: @convention(block) (Int) -> Int, _ h: @convention(thin) (Int) -> Int) {}
func f15(_ f: (Int...) -> Void, _ g: (@autoclosure () -> Int) -> Void) {}
func f16(_ x: (() -> Int, String), _ y: ((Int) -> Int, Int)?) {}
func f17<T, U>(_ f: (T) -> U, _ g: (U) -> () -> T, _ h: (Gen<T>) -> Void) {}
func f18<T: Cls>(_ f: (T) -> T, _ g: ([T]) -> T?) {}
func f19(_ f: (sending Cls) -> sending Cls) {}
func f20(_ f: (isolated Act, Int) -> Void) {}
func f21<E: Error>(_ f: () throws(E) -> Void, _ g: () throws(Never) -> Void) {}
func f22(_ f: () -> Never, _ g: (()) -> Void, _ h: ((), Int) -> Void) {}
func f23<each T>(_ f: (repeat each T) -> Void, _ g: () -> (repeat each T)) {}
func f24(_ f: inout () -> Void, _ g: consuming @escaping () -> Void, _ h: borrowing @escaping (Int) -> Int) {}
func g1() -> () -> Void { {} }
func g2() -> (Int) -> String { { _ in "" } }
func g3<T>(_ x: T) -> () -> T { { x } }
func g4<T>(_ x: T) -> (T) -> () -> T { { a in { a } } }
func g5() -> (() -> Void)? { nil }
func g6() -> (() -> Void, Int) { ({}, 1) }
func g7() -> @MainActor @Sendable () -> Void { {} }
func g8() -> [(Int) -> Int] { [] }
func id<T>(_ x: T) -> T { x }
struct Box<T> { var f: T; var g: () -> T; var h: T?; var i: (T, Int)
  func take(_ x: T) {}
  func give() -> T { f }
  func fn(_ x: (T) -> Void) {} }
func useBoxes(_ a: Box<() -> Void>, _ b: Box<(Int) -> Int>, _ c: Box<Int.Type>, _ d: Box<Cls.Type>) {
  let x = a.f; x()
  let y = b.f; _ = y(1)
  a.take({})
  _ = b.give()
  b.fn({ _ in })
  let z = a.h; z?()
  let w = b.g; _ = w()(1)
  _ = c.f
  _ = id({ (x: Int) in x })
  _ = id((1, { (x: String) in x }))
  _ = id(Int.self)
  _ = d.g()
}
