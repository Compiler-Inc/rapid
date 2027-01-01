public protocol P {}
public struct V<let n: Int> { public func m() {}; public func w() where n == 3 {} 
  public func t<let k: Int>(_ v: V<k>) {} }
public struct V2<X, let n: Int> { public func m() {} }
extension V where n == 4 { public func e4() {} }
extension V where n == 0 { public func e0() {} }
extension V where n == 1 { public func e1() {} }
extension V where n == -1 { public func en() {} }
extension V where n == -5 { public func en5() {} }
extension V: P where n == 12 {}
extension V2 where X: P { public func e5() {} }
extension V2 where n == 100 { public func e6() {} }
public func f1<let n: Int>(_ v: V<n>) {}
public func f2<T, let n: Int>(_ v: V2<T, n>) {}
public func f3<let n: Int, T: P>(_ v: V2<T, n>) {}
public func f4<let n: Int, let k: Int>(_ v: V<n>, _ w: V<k>) {}
public func f5(_ v: V<7>) {}
public func f6<let n: Int>(_ v: InlineArray<n, Int>) {}
