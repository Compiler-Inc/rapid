public protocol P {}
public protocol P2 {}
public class C {}
public protocol Q { associatedtype A; associatedtype B }
public struct G<X> { public struct N<Y> {}; public struct NN {} }
public struct G2<X, Y> {}
public struct GP<X: P> {}
public struct GQ<X: Q> {}
extension G { public func e0() {}; public var v0: Int { 0 } }
extension G where X: P { public func e1() {}; public var v1: Int { 0 }; public func e1t<T: P>(_ t: T) {}
  public struct In {}; public struct InG<Z> { public func m() {} }; public static var sv: Int { 1 }; public init(q: X) { } }
extension G where X == Int { public func e2() {} }
extension G where X: C { public func e3() {} }
extension G where X: AnyObject { public func e4() {} }
extension G where X: Q { public func e5() {} }
extension G where X: Q, X.A: P { public func e6() {} }
extension G where X: Q, X.A == Int { public func e7() {} }
extension G where X: Q, X.A == X.B { public func e8() {} }
extension G where X: P & P2 { public func e9() {} }
extension G where X == String { public func e10() {} }
extension G where X == [Int] { public func e11() {} }
extension G where X == G<Int> { public func e12() {} }
extension G<Int> { public func e13() {} }
extension G2 where X: P { public func f1() {} }
extension G2 where Y: P { public func f2() {} }
extension G2 where X: P, Y: P { public func f3() {} }
extension G2 where X == Y { public func f4() {} }
extension G2 where Y == Int { public func f5() {} }
extension G2 where X == Int, Y == Int { public func f6() {} }
extension G2 where X: Q, X.A == Y { public func f7() {} }
extension GP where X: P2 { public func h1() {} }
extension GP where X: P { public func h2() {} }
extension GP { public func h3() {} }
extension GQ where X.A: P { public func i1() {} }
extension GQ where X.A == Int { public func i2() {} }
extension GQ where X.A == X.B { public func i3() {} }
extension GQ where X.A: AnyObject { public func i4() {} }
extension GQ where X.A: C { public func i5() {} }
extension G.N where X: P { public func j1() {} }
extension G.N where Y: P { public func j2() {} }
extension G.N where X: P, Y: P { public func j3() {} }
extension G.N where X == Y { public func j4() {} }
extension G.N where Y == Int { public func j5() {} }
extension G.N where Y: AnyObject { public func j6() {} }
extension G.N where Y: C { public func j7() {} }
extension G.N where Y: Q, Y.A: P { public func j8() {} }
extension G.N where Y: Q, Y.A == Int { public func j9() {} }
extension G.N { public func j10() {} }
extension G.NN where X: P { public func l1() {} }
extension G.NN { public func l0() {} }
// other-module types
extension Array { public func a0() {}; public func a1<T>(_ t: T) {} }
extension Array where Element: P { public func a2() {}; public var av: Int { 0 } }
extension Array where Element == Int { public func a3() {} }
extension Array where Element: Hashable { public func a4() {} }
extension Dictionary where Value: P { public func d1() {} }
extension Dictionary where Key == String, Value: P { public func d2() {} }
extension Dictionary where Key == String, Value == Int { public func d3() {} }
extension Optional where Wrapped: P { public func o1() {} }
extension Optional where Wrapped: Collection { public func o2() {} }
extension Sequence where Element: P { public func s1() {} }
extension Sequence where Element == Int { public func s2() {} }
extension Sequence where Element: Hashable { public func s3() {} }
extension Sequence { public func s0() {}; public func s0t<T: P>(_ t: T) {} ; public func s0r<T>(_ t: T) -> [Element] where Element == T { [] } }
extension Collection where Element: P, Index == Int { public func c1() {} }
extension Collection where SubSequence.Element: P { public func c2() {} }
extension Collection where Element: Sequence, Element.Element: P { public func c3() {} }
extension Collection where Element: Sequence, Element.Element == Int { public func c4() {} }
extension String { public func st<T: P>(_ t: T) {} }
extension Int { public func it<T: P>(_ t: T) {} }
