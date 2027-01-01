public protocol P {}
public protocol P2 {}
public class C {}
public protocol Q { associatedtype A; associatedtype B }
public struct S0 { 
  public func a<T>(_ t: T) {}
  public func b<T: P>(_ t: T) {}
  public init<T: P>(_ t: T) {}
  public init<T: P>(lab t: T) {}
  public subscript<T: P>(_ t: T) -> Int { get { 0 } set {} }
  public subscript<T: P>(lab t: T) -> T { t }
  public static func sf<T: P>(_ t: T) {}
}
public struct G<X> {
  public func a0() {}
  public func a1(_ x: X) {}
  public func a<T>(_ t: T) {}
  public func a2<T, U>(_ t: T, _ u: U) {}
  public func b<T: P>(_ t: T) {}
  public func bu<T, U: P>(_ t: T, _ u: U) {}
  public func w() where X: P {}
  public func wC() where X: C {}
  public func wAny() where X: AnyObject {}
  public func wInt() where X == Int {}
  public func wT<T: P>(_ t: T) where X: P {}
  public func wT2<T: P2>(_ t: T) where X: P {}
  public func wTX<T: Q>(_ t: T) where T.A == X {}
  public func wXT<T>(_ t: T) where X: Q, X.A == T {}
  public func wXA() where X: Q, X.A: P {}
  public func wTA<T: Q>(_ t: T) where T.A: P {}
  public func wTAany<T: Q>(_ t: T) where T.A: AnyObject {}
  public func wTAsup<T: Q>(_ t: T) where T.A: C {}
  public func wTany<T: AnyObject>(_ t: T) {}
  public func wTsup<T: C>(_ t: T) {}
  public func wTint<T: Q>(_ t: T) where T.A == Int {}
  public func wU<T, U: Q>(_ t: T, _ u: U) where U.A: P {}
  public init(_ x: X) where X: P {}
  public init<T: P>(t: T) {}
  public subscript(_ x: X) -> Int where X: P { 0 }
  public subscript<T: P>(t t: T) -> Int { 0 }
  public struct N<Y> { public func n0() {}
    public func n1<Z>(_ z: Z) {}
    public func n2<Z: P>(_ z: Z) {}
    public func n3() where X: P {}
    public func n4() where Y: P {}
    public func n5<Z: Q>(_ z: Z) where Z.A == X, Z.B == Y {}
    public func n6() where X == Y {}
  }
  public struct NN { public func n0() {}
    public func n1<Z>(_ z: Z) {}
    public struct NNN<W> { public func n1<Z: P>(_ z: Z) {} }
  }
}
public struct GP<X: P> { public func a() {}
  public func w() where X: P2 {}
  public func t<T: P2>(_ t: T) {} }
public struct GQ<X: Q> { public func a() {}
  public func w() where X.A: P {}
  public func w2() where X.A == Int {}
  public func w3() where X.A == X.B {}
  public func t<T: Q>(_ t: T) where T.A == X.A {} }
public protocol R { associatedtype A; associatedtype D: Q
  func r0(); func r1<T>(_ t: T); func r2<T: P>(_ t: T); func r3<T: Q>(_ t: T) where T.A == A
  func r4<T: Q>(_ t: T) where T.A == D.A 
  init<T: P>(_ t: T)
  subscript<T: P>(_ t: T) -> A { get } }
extension R { public func x0() {}
  public func x1<T>(_ t: T) {}
  public func x2<T: P>(_ t: T) {}
  public func x3() where Self: P {}
  public func x4() where A: P {}
  public func x5() where A == Int {}
  public func x6() where Self: AnyObject {}
  public func x7() where Self: C {}
  public func x8() where D.A: P {}
  public func x9<T: Q>(_ t: T) where T.A == A {} }
extension R where A: P { public func y0() {}; public var yv: Int { 0 } }
extension R where Self: P { public func y1() {} }
extension R where Self: AnyObject { public func y2() {} }
extension R where Self: C { public func y3() {} }
extension R where A == Int { public func y4() {} }
extension R where D.A == A { public func y5() {} }
extension R where D.A: P { public func y6() {}; public func y6t<T: P>(_ t: T) {} }
