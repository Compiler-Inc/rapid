public protocol P: ~Copyable {}
public protocol PC {}
public protocol PE: ~Copyable, ~Escapable {}
public struct N<X: ~Copyable>: ~Copyable { 
  public func m() {}
  public func mt<T>(_ t: T) {}
  public func mtn<T: ~Copyable>(_ t: borrowing T) {}
  public func mw() where X: PC {}
  public func mp() where X: P {}
  public var v: Int { 0 }
  public init() {}
  public subscript(_ i: Int) -> Int { 0 }
  public struct In { public func q() {} }
  public struct InG<Y: ~Copyable>: ~Copyable { public func q() {} }
  public static func s() {}
}
public struct NE<X: ~Copyable & ~Escapable>: ~Copyable, ~Escapable { @_lifetime(immortal) init() {}; public func m() {} }
public struct N2<X: ~Copyable, Y>: ~Copyable { public func m() {} }
public struct N3<X, Y: ~Copyable>: ~Copyable { public func m() {} }
public struct N4<X: ~Copyable, Y: ~Copyable>: ~Copyable { public func m() {} }
public struct NP<X: P & ~Copyable>: ~Copyable { public func m() {} }
extension N { public func e0() {} }
extension N where X: ~Copyable { public func e1() {}; public var ev: Int { 0 }; public func e1t<T: ~Copyable>(_ t: borrowing T) {} }
extension N where X: P { public func e2() {} }
extension N where X: P & ~Copyable { public func e3() {} }
extension N where X == Int { public func e4() {} }
extension N4 where X: ~Copyable { public func e5() {} }
extension N4 where Y: ~Copyable { public func e6() {} }
extension N4 where X: ~Copyable, Y: ~Copyable { public func e7() {} }
extension N4 { public func e8() {} }
extension N: Copyable where X: Copyable {}
extension N: PC where X: Copyable {}
extension N: P where X: ~Copyable {}
extension N2: P where X: ~Copyable {}
extension N4: P where X: ~Copyable, Y: P & ~Copyable {}
extension P where Self: ~Copyable { public func pe1() {} }
extension P { public func pe2() {} }
extension PE where Self: ~Copyable & ~Escapable { public func pe3() {} }
extension PE where Self: ~Copyable { public func pe4() {} }
extension PE { public func pe5() {} }
public func use1<T: ~Copyable>(_ n: borrowing N<T>) {}
public func use2<T>(_ n: borrowing N<T>) {}
public func ord1<T: ~Copyable, U: P & ~Copyable>(_ n: borrowing T, _ u: borrowing U) {}
public func ord2<T: ~Copyable & ~Escapable, U: ~Copyable & ~Escapable>(_ n: borrowing T, _ u: borrowing U) {}
public enum NEn<X: ~Copyable>: ~Copyable { case a(X), b }
public final class NC<X: ~Copyable> { public init() {}; public func m() {}; public var st: Int = 0 }
extension Optional where Wrapped: ~Copyable { public func oo() {} }
@_preInverseGenerics public func pre<T: ~Copyable>(_ t: borrowing T) {}
