public protocol P { func p() }
public protocol P2 { associatedtype Z; func p2() }
public class C {}
public protocol Q { associatedtype A; associatedtype B }
public struct S0: P { public func p() {} }
public struct G<X>: P { public func p() {}; public struct N<Y> {}; public struct NN {} }
public struct G1<X> {}
public struct G2<X, Y> {}
public struct GP<X: P> {}
public struct GQ<X: Q> {}
extension G1: P where X: P { public func p() {} }
extension G1: P2 where X: P2 { public typealias Z = X.Z; public func p2() {} }
extension G2: P where X: P, Y: P { public func p() {} }
extension G2: P2 where Y == Int { public typealias Z = X; public func p2() {} }
extension GP: P { public func p() {} }
extension GP: P2 where X: P2 { public typealias Z = Int; public func p2() {} }
extension GQ: P where X.A: P { public func p() {} }
extension GQ: P2 where X.A == Int { public typealias Z = Int; public func p2() {} }
extension G.N: P where X: P, Y: P { public func p() {} }
extension G.NN: P where X: P { public func p() {} }
extension G.N: P2 where Y: AnyObject { public typealias Z = Int; public func p2() {} }
extension Array: P where Element: P { public func p() {} }
extension Array: P2 where Element: C { public typealias Z = Int; public func p2() {} }
extension Optional: P where Wrapped == Int { public func p() {} }
extension Dictionary: P where Key: P2, Value: P { public func p() {} }
extension G1: Equatable where X: Equatable { public static func == (a: Self, b: Self) -> Bool { true } }
extension G1: Hashable where X: Hashable { public func hash(into h: inout Hasher) {} }
extension GQ: Equatable where X.A: Equatable, X.B: Equatable { public static func == (a: Self, b: Self) -> Bool { true } }
public struct EQ<X> { var x: X }
extension EQ: Equatable where X: Equatable {}
extension EQ: Encodable where X: Encodable {}
public func use<T: P>(_ t: T) { t.p() }
public func useall(_ a: [S0], _ g: G1<S0>, _ d: G2<S0,S0>) { use(a); use(g); use(d) }
