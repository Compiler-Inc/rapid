public protocol A { func a(); func b(_ x: Int) -> Int; var c: Int { get set }; func d() throws; func e() async throws; static func f(); func g<T: Equatable>(_ t: T); subscript(i: Int) -> Int { get set } ; associatedtype X: Equatable = Int; associatedtype Y: Hashable; func h(_ x: X); func i() -> Self; var j: Int { get } ; init?(k: Int) }
extension A { public func a() {}; public func b(_ x: Int) -> Int? { nil }; public var c: Int { 1 }; public func d() {}; public func e() async {}; public static func f() {}; public func g<T>(_ t: T) {}; public subscript(i: Int) -> Int { i }; public func h(_ x: X) {}; public func i() -> Self { self }; public var j: Int { get { 1 } set {} }; public init(k: Int) { fatalError() } }
public protocol B { func a(); func b(); func c(); func d() ; func e() }
public protocol C: B { func a2(); func b2() ; func a() }
extension B { public func a2() {}; @usableFromInline func b() {}; package func c() {} ; @_disfavoredOverload public func d() {} }
extension B where Self: C { public func a() {}; public func b2() {}; public func e() {} }
extension C { public func b2() {} }
public protocol D { func a(); func b(_ x: Int); func b(_ x: String) }
extension D { public func a() {}; public func a<T>(_ x: T = 1) {}; public func b<T>(_ x: T) {} }
extension D where Self: AnyObject { public func b(_ x: Int) {} }
public protocol E: AnyObject { func a(); associatedtype Z = Self }
extension E where Self: E { public func a() {} }
infix operator <+>
public protocol F { static func <+> (a: Self, b: Self) -> Self; func m(); mutating func n(); func o(); var p: Int { get } ; associatedtype V: Equatable; associatedtype W: B where W == G1; func q(_ f: (Int) throws -> Void) }
public struct G1: B { public func a() {}; public func c() {} ; public func b() {}; public func e() {} }
public func <+> <T: F>(a: T, b: T) -> T { a }
extension F { public mutating func m() {}; public func n() {}; public func o() {}; public func o(_ x: Int = 1) {}; public func q(_ f: (Int) -> Void) {} }
extension F where V: Equatable { public var p: Int { 1 } }
public protocol H: F, C { associatedtype V = String; func a3() }
extension B { public func a3() {} }
extension F { public func a3() {} }
public protocol I: A { associatedtype X: Comparable }
public protocol J: A { associatedtype X: Comparable = String; associatedtype Y: Comparable }
public protocol K: A where Y: Comparable, X: Comparable {}
public protocol L: I where X: CustomStringConvertible {}
