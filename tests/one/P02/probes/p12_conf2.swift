public protocol P { func p() }
public protocol P2 { func p2() }
public protocol P3 { func p3<T: P>(_ t: T) }
public protocol Q { associatedtype A; associatedtype B }
public protocol QP { associatedtype A: P; func a() -> A }
public class C {}
public class Cx<X> {}
public class Sub<X>: Cx<X> {}
public struct G2<X, Y> {}
public struct G3<X, Y, Z> {}
public struct H<X> {}
extension G2: P where X: P, Y == Int { public func p() {} }
extension G2: P2 where X == Y { public func p2() {} }
extension G2: P3 where Y: P, X == String { public func p3<T: P>(_ t: T) {} }
extension G3: P where X == Int, Y == Int, Z == Int { public func p() {} }
extension G3: P2 where X == [Y] { public func p2() {} }
extension G3: P3 where X: Q, X.A == Y, Z: AnyObject { public func p3<T: P>(_ t: T) {} }
extension H: P where X: Q & P, X.A: P { public func p() {} }
extension H: P2 where X == G2<Int, String> { public func p2() {} }
extension H: P3 where X: C { public func p3<T: P>(_ t: T) {} }
extension H: QP where X: QP { public func a() -> X.A { fatalError() } }
extension H: Sequence, IteratorProtocol where X: Hashable { public mutating func next() -> X? { nil } }
extension Cx: P where X: P { public func p() {} }
extension Cx: P2 { public func p2() {} }
extension Cx: P3 where X: P { public func p3<T: P>(_ t: T) {} }
extension Result: P where Success: P, Failure == Never { public func p() {} }
extension Result: P2 where Success: P { public func p2() {} }
extension Dictionary: P2 where Key == String, Value == Int { public func p2() {} }
extension Range: P where Bound: P { public func p() {} }
extension Range: P2 where Bound == Int { public func p2() {} }
extension Set: P where Element: P { public func p() {} }
func need<T: P>(_ t: T) {}
func need2<T: P2>(_ t: T) {}
public func u1<T: P>(_ g: G2<T, Int>, _ c: Cx<T>, _ s: Sub<T>) { need(g); need(c); need(s) }
public func u2(_ g: G2<Int,Int>, _ c: Cx<Int>, _ r: Range<Int>, _ d: [String: Int]) { need2(g); need2(c); need2(r); need2(d) }
public func u3(_ g: G2<Cx<Int>, Int>, _ h: H<G2<Int, String>>) { need2(h) }
