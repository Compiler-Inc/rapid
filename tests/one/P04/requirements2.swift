public protocol A { func a() async; func b() -> Any; func c(_ f: @escaping @Sendable () -> Void); mutating func d(); func e(_ x: Int?); var f: Int { get throws }; func g() -> Int?; init(z: Int); func h(_ x: borrowing K); func i(_ x: K) }
public class K {}
public class KK2: K {}
public protocol B: A { func a(); func b() -> Int; func c(_ f: @escaping () -> Void); func d(); func e(_ x: Int); var f: Int { get }; func g() -> Int; func h(_ x: consuming K); func i(_ x: K?) }
public protocol Z1 { func f() ; associatedtype T}
public protocol Y1: Z1 { func f(); associatedtype T }
public protocol X1 { func f(); associatedtype T }
public protocol W1: Z1, X1 { func f(); associatedtype T; func use(_ t: T) }
public protocol V1: Y1, X1 { }
public protocol O1 { static func + (a: Self, b: Self) -> Self; static func == (a: Self, b: Self) -> Bool; static prefix func - (a: Self) -> Self; static func s() }
public protocol O2: O1 { static func + (a: Self, b: Self) -> Self; static func == (a: Self, b: Self) -> Bool; static prefix func - (a: Self) -> Self; static func s() }
public protocol O3: Equatable { static func == (a: Self, b: Self) -> Bool; static func + (a: Self, b: Self) -> Self }
public protocol O4: Comparable { static func < (a: Self, b: Self) -> Bool }
