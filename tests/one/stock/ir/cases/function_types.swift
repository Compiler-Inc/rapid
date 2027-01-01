// How stock lowers function types that stand behind `for <...>`.
func id<T>(_ x: T) -> T { x }
func make<T>(_ f: () throws -> T) rethrows -> T { try f() }
struct Bad: Error {}
class C {}
func a1() -> () -> Void { make { { } } }
func a2() -> (Int) throws -> String { make { { _ in "" } } }
func a3() -> (inout Int, C) -> (Int, C) { make { { (a: inout Int, b: C) -> (Int, C) in (a, b) } } }
func a4() -> @Sendable (Int) async throws -> C { let f: @Sendable (Int) async throws -> C = { _ in C() }; return id(f) }
func a5() -> (Int) throws(Bad) -> C { make { { _ in C() } } }
func a6() -> ((Int) -> Int) -> Int { make { { $0(1) } } }
func a7() -> (@escaping (Int) -> C) -> Int { make { { _ in 1 } } }
func a8() -> (() -> C)? { make { { C() } } }
func a9() -> @MainActor (Int) -> Int { let f: @MainActor (Int) -> Int = { $0 }; return id(f) }
func b1() -> (__owned C, consuming String) -> Int { let f: (__owned C, consuming String) -> Int = { _, _ in 1 }; return id(f) }
func b2() -> @convention(block) (Int) -> Int { make { { $0 } } }
func b3() -> @convention(c) (Int) -> Int { make { { $0 } } }
func b4() -> (() -> Int, C) { make { ({ 1 }, C()) } }
func b5() -> [() -> Int] { make { [{ 1 }] } }
func b6() -> ((Int, C)) -> C { make { { $0.1 } } }
func b7<T, U>(_ t: T, _ u: U) -> (T) -> U { make { { _ in u } } }
func b8() -> (Int...) -> Int { make { { (x: Int...) in 1 } } }
func b9() -> (borrowing C) -> Int { make { { (_: borrowing C) in 1 } } }
func c1() -> (() -> C.Type, Int.Type) { make { ({ C.self }, Int.self) } }
func c2() -> () -> C.Type { make { { C.self } } }
func c3() -> (Int.Type) -> Int { make { { _ in 1 } } }
func c4() -> @isolated(any) () async -> Int { make { { 1 } } }
func c5() -> () -> () -> Int { make { { { 1 } } } }
func inoutFn(_ f: inout () -> Void, _ g: () -> Void, _ h: (() -> Void)?, _ i: @autoclosure () -> Int, _ j: @autoclosure @escaping () -> Int) {}
protocol TakesFn { func t(_ f: inout () -> Void, _ g: () -> Void, _ i: @autoclosure () -> Int, _ j: @autoclosure @escaping () -> Int, _ m: (() -> Void)...) }
func useFn(_ x: any TakesFn) { var f: () -> Void = {}; x.t(&f, {}, 1, 2, {}) }
