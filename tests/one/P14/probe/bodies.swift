// For test_bodies.c. The parameters of a function are the types that the closure of that name in d_capt.swift captures, its
// result is the type of the closure.
class Cls { var n: Int = 1 }
protocol P {}
struct Hold { var s: String }
struct NC: ~Copyable { var n: Int }
actor Act { var n: Int = 0 }
struct SS { var a: String }
func weakSelf(_ c: Cls?) -> () -> Void {}
func strongSelf(_ c: Cls) -> () -> Void {}
func c1(_ a: Int, _ s: String, _ c: Cls, _ p: any P) -> () -> Void {}
func c3(_ a: Int, _ s: String, _ k: Hold) -> () -> Void {}
func c5<T>(_ t: T, _ o: T?) -> () -> Void {}
func c6<T>(_ v: T, _ t: T) -> () -> Void {}
func c7(_ f: @escaping (Int) -> Int) -> () -> Void {}
func c7n(_ f: (Int) -> Int) -> () -> Void {}
func c8(_ x: Int, _ y: String) -> () -> Void {}
func l1() -> () -> Void {}
func l2() -> (Int) -> String {}
func l3(_ s: String) -> () -> Void {}
func l4(_ n: Int) -> () -> Void {}
func c12<T: P>(_ t: T) -> () -> any P {}
func c13(_ a: (Int, String), _ m: Any.Type, _ i: Int.Type) -> () -> Void {}
func c14(_ v: Int...) -> () -> Void {}
func c15a() -> (Int, Int) -> Int {}
func c15b() -> (String) throws -> Void {}
func c15c() -> () async -> Int {}
func c18() -> @Sendable () -> Void {}
func c19(_ a: borrowing NC) -> () -> Void {}
func act(_ a: Act) -> () -> Void {}
func c22(_ a: Int, _ c: Cls) -> () -> Int {}
func ss(_ s: SS) -> () -> Void {}
func c23(_ e: (), _ ev: ()) -> () -> Void {}
func getter(_ q: Int?) -> () -> Int {}
func setter(_ q: Int?) -> (Int) -> Void {}
struct G<T> { func loc<U>(_ t: T) -> (U) -> (T, U) {} }
// The same function type for more and more general patterns: see patterns() there.
func exact() -> (Int, String) -> String {}
func oneT<T>() -> (T, String) -> String {}
func bothT<T, U>() -> (T, U) -> U {}
// An enum case is a function; its payload is what stands in the value.
struct One { var n: Int }
enum Pays<T> { case one(T), two(T, String), none }
func payloads(_ o: One?, _ e: ()?, _ f: (() -> Void)?, _ p: Pays<() -> Void>, _ s: Hold?) {}
