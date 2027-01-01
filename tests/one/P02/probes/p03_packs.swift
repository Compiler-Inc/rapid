public protocol P {}
public class C {}
public protocol Q { associatedtype A }
public struct G<X> {}
public struct PG<each X> {}
public func k1<each T>(_ a: repeat each T) {}
public func k1P<each T: P>(_ a: repeat each T) {}
public func k1any<each T: AnyObject>(_ a: repeat each T) {}
public func k1C<each T: C>(_ a: repeat each T) {}
public func k2<each T, each U>(_ a: repeat each T, b: repeat each U) {}
public func k2P<each T: P, each U: P>(_ a: repeat each T, b: repeat each U) {}
public func k2shape<each T, each U>(_ a: repeat (each T, each U)) {}
public func k3shape<each T, each U, each V>(_ a: repeat (each T, each U, each V)) {}
public func k3shape2<each T, each U, each V>(_ a: repeat (each U, each V), t: repeat each T) {}
public func ks<S, each T>(_ s: S, _ a: repeat each T) {}
public func ksP<S: P, each T: P>(_ s: S, _ a: repeat each T) {}
public func kTs<each T, S>(_ a: repeat each T, s: S) {}
public func kA<each T: Q>(_ a: repeat each T) where repeat (each T).A: P {}
public func kAA<each T: Q, each U: Q>(_ a: repeat each T, b: repeat each U) where repeat (each T).A == (each U).A {}
public func kAU<each T: Q, each U>(_ a: repeat each T, b: repeat each U) where repeat (each T).A == each U {}
public func kG<each T>(_ a: repeat G<each T>) {}
public func kPG<each T>(_ a: PG<repeat each T>) {}
public func kPG2<each T, each U>(_ a: PG<repeat G<each T>>, _ b: PG<repeat each U>) {}
public func kret<each T>(_ a: repeat each T) -> (repeat each T) { (repeat each a) }
public func kclos<each T>(_ a: (repeat each T) -> Void) {}
public func kclosA<each T: Q>(_ a: (repeat (each T).A) -> Void, _ t: repeat each T) {}
public func kopt<each T>(_ a: repeat (each T)?) {}
public func karr<each T>(_ a: repeat [each T]) {}
extension PG { public func m0() {}
  public func m1<each Y>(_ y: repeat each Y) {}
  public func m2<each Y>(_ y: repeat (each X, each Y)) {}
  public func m3() where repeat each X: P {} }
extension PG where repeat each X: P { public func e1() {} }
extension PG: P where repeat each X: P {}
public struct PS<S, each X: P> { public func q() {} }
public struct Two<each A, S> { public func q() {} }
