public protocol P { func p() }
public protocol Q { associatedtype A; associatedtype B }
@inline(never) func sink<T>(_ t: T) {}
public func outer<T>(_ t: T) { 
  func in0() { sink(t) }
  func in1<U>(_ u: U) { sink(t); sink(u) }
  func in2<U: P>(_ u: U) { sink(t); sink(u) }
  func inN() { sink(1) }
  in0(); in1(1); inN(); let c = { sink(t) }; c(); let d: (T) -> Void = { sink($0) }; d(t) }
public func outerP<T: P, U: Q>(_ t: T, _ u: U) where U.A: P { 
  func in0() { sink(t) }
  func in1<V: P>(_ v: V) { sink(t); sink(v) }
  func inN() { sink(1) }
  in0(); in1(t); inN(); let c = { sink(t); sink(u) }; c() }
public struct G<X> { 
  public func outer<T>(_ x: X, _ t: T) { 
    func in0() { sink(t); sink(x) }
    func in1<U: P>(_ u: U) { sink(t); sink(u); sink(x) }
    func inN() { }
    in0(); inN(); let c = { sink(t) }; c() }
  public func o2(_ x: X) { func in0() { sink(x) }; in0()
    func in1<U, V>(_ u: U, _ v: V) { sink(x) }; in1(1, 2) }
  public func defA<T: P>(_ t: T, _ i: Int = 3) {} 
  public struct N<Y> { public func o<A, B, C>(_ a: A, _ b: B, _ c: C) where B: P, C: P { func in0() { sink(a) }; in0() ; func in1<W: P>(_ w: W) { sink(a) } } }
}
extension G where X: P { public func ce(_ x: X) { func in0() { sink(x) }; in0(); let c = { sink(x) }; c() } }
public enum E<X> { case a(X), b; indirect case c(E<X>) }
public enum EP<X: P> { case a(X), b }
public enum E2<X: P, Y> { case a(X, Y), b(lab: Y) }
public func defT<T: P>(_ t: T, _ i: Int = 3) {}
public class CG<X: P> { public init(_ x: X) {}; public func m<T: P>(_ t: T) {}; public var v: X { fatalError() }; public class func cf<T>(_ t: T) {} }
public func + <T: P>(a: T, b: T) -> T { a }
prefix operator +++
public prefix func +++ <T: P>(a: T) -> T { a }
public func eff1<T: P>(_ t: T) async throws -> T { t }
public func eff2<T: P, Er: Error>(_ t: T, _ e: Er) async throws(Er) {}
public func eff3<T: P>(_ t: () throws -> T) rethrows {}
public func eff4<T: P>(_ t: sending T) {}
public func eff5<T: P>(_ t: T.Type) -> T? { nil }
@MainActor public func eff6<T: P>(_ t: @escaping @Sendable (T) async -> Void) {}
public func eff7<T: P>(_ t: isolated T) where T: Actor {}
public var gen: Int { get { 0 } }
@_specialize(where T == Int) @_specialize(where T: _Trivial) @_specialize(where T: _RefCountedObject) @_specialize(where T: _NativeRefCountedObject) @_specialize(where T: _Trivial(64)) @_specialize(where T: _Trivial(64, 32)) @_specialize(where T: _TrivialAtMost(64)) @_specialize(where T: _TrivialAtMost(64, 16)) @_specialize(where T: _NativeClass) @_specialize(where T: _Class) @_specialize(where T: _BridgeObject) @_specialize(where T: _TrivialStride(128))
public func spec<T>(_ t: T) {}
@_specialize(where T == Int, U: _Trivial) @_specialize(kind: partial, where U: _Trivial(8))
public func spec2<T, U>(_ t: T, _ u: U) {}
