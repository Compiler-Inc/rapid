public class Kp {}; public struct Er: Error {}
public protocol A0 { func a(); consuming func b(); borrowing func c(); func d(_ x: borrowing Kp); func e(_ x: consuming Kp); func f(_ x: sending Kp); func g() -> sending Kp; func h(_ f: () -> Void); func i(_ f: @escaping () -> Void); func j(_ x: Kp) }
public protocol A1: A0 { consuming func a(); func b(); consuming func c(); func d(_ x: Kp); func e(_ x: Kp); func f(_ x: Kp); func g() -> Kp; func h(_ f: @escaping () -> Void); func i(_ f: () -> Void); func j(_ x: sending Kp) }
public protocol A2: A0 { borrowing func a(); borrowing func b(); func c(); func d(_ x: consuming Kp); func e(_ x: borrowing Kp); func h(_ f: () throws -> Void); func i(_ f: @escaping @Sendable () -> Void); func j(_ x: __owned Kp) }
public protocol G0 { func a<T>(_ t: T); func b<T: Equatable>(_ t: T); subscript<T>(t: T) -> T { get }; func c(_ s: some Equatable); init<T>(t: T); associatedtype E; func d(_ e: E); func e(_ e: [E]) -> Self }
public protocol G1: G0 { func a<U>(_ t: U); func b<U: Equatable>(_ t: U); subscript<U>(t: U) -> U { get }; func c(_ s: some Equatable); init<U>(t: U); func d(_ e: E); func e(_ e: [E]) -> Self }
public protocol G2: G0 { func a<U: Equatable>(_ t: U); func b<U>(_ t: U) where U: Equatable; associatedtype E: Equatable; func d(_ e: E) }
public protocol G3: G1, G2 { func d(_ e: E); func a<U>(_ t: U); init<U>(t: U) }
public protocol M0 { @MainActor func a(); nonisolated func b(); func c() ; static func d(); init(x: Int); init?(y: Int); init!(z: Int); func f() async; func g() throws }
public protocol M1: M0 { func a(); func b(); static func d(); init!(y: Int); init(z: Int); func g() throws(Er) }
public protocol L0 { var a: Int? { get }; var b: Int! { get }; var c: Int { get }; static var d: Int { get }; subscript(x: Int) -> Int { get }; subscript(y y: Int) -> Int { get } }
public protocol L1: L0 { var a: Int! { get }; var b: Int? { get }; static var d: Int { get }; subscript(z: Int) -> Int { get }; subscript(x y: Int) -> Int { get } }
public protocol N0 { func a() -> Int?; func b() -> Int!; func c(_ x: Int!); func d(_ x: Int?); func e(_ x: inout Int!) }
public protocol N1: N0 { func a() -> Int!; func b() -> Int?; func c(_ x: Int?); func d(_ x: Int!); func e(_ x: inout Int?) }
