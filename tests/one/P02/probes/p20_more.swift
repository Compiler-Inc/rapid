public protocol P {}
public protocol P2 {}
public class C {}
public class D: C {}
public class E<X>: C {}
public protocol PCls: C {}
public struct Box<X> {}
public struct Conf: Q { public typealias A = Int; public typealias B = String }
public protocol Q { associatedtype A; associatedtype B }
// same name in unrelated protocols, order of names against protocols
public protocol Bq { associatedtype Zz }
public protocol Zq { associatedtype Aa }
public func a01<T: Bq & Zq>(_ t: T) where T.Zz == T.Aa {}
public func a02<T: Bq, U: Zq>(_ t: T, _ u: U) where T.Zz == U.Aa {}
public protocol R1 { associatedtype S; associatedtype X }
public protocol R0 { associatedtype S; associatedtype Y }
public func a03<T: R1 & R0>(_ t: T) where T.S: P {}
public func a04<T: R1 & R0>(_ t: T) where T.S == T.X {}
public func a05<T: R1 & R0>(_ t: T) where T.S == T.Y {}
public protocol R2: R1 { associatedtype S; associatedtype W }
public func a06<T: R2>(_ t: T) where T.S: P {}
public func a07<T: R2 & R0>(_ t: T) where T.S: P {}
public func a08<T: R2>(_ t: T) where T.S == T.W {}
public func a09<T: R2>(_ t: T) where T.X == T.W {}
// protocols with requirements
public protocol Chain { associatedtype Next: Chain; associatedtype V }
public protocol Loop { associatedtype Next: Loop where Next.Next == Self; associatedtype V }
public protocol Idem { associatedtype Sub: Idem where Sub.Sub == Sub, Sub.V == V; associatedtype V }
public protocol Fix { associatedtype A: P where A == Box2<B>; associatedtype B }
public struct Box2<X>: P {}
public protocol Known { associatedtype A where A == Int; associatedtype B: Q where B.A == A }
public protocol Sup { associatedtype A: C; associatedtype B: AnyObject }
public func b01<T: Chain>(_ t: T) where T.Next.Next == T {}
public func b02<T: Chain>(_ t: T) where T.Next == T {}
public func b03<T: Chain>(_ t: T) where T.Next.Next.V: P {}
public func b04<T: Loop>(_ t: T) where T.Next.V: P {}
public func b05<T: Loop>(_ t: T) where T.Next.Next.V: P {}
public func b06<T: Loop, U: Loop>(_ t: T, _ u: U) where T.Next == U {}
public func b07<T: Loop, U: Loop>(_ t: T, _ u: U) where T.Next.V == U.V {}
public func b08<T: Idem>(_ t: T) where T.Sub.V: P {}
public func b09<T: Idem>(_ t: T) where T.Sub.Sub.Sub: P {}
public func b10<T: Idem>(_ t: T) where T.Sub == T {}
public func b11<T: Idem, U: Idem>(_ t: T, _ u: U) where T.Sub.Sub == U.Sub {}
public func b12<T: Fix>(_ t: T) where T.A: P {}
public func b13<T: Fix>(_ t: T) where T.B == Int {}
public func b14<T: Fix, U: Fix>(_ t: T, _ u: U) where T.A == U.A {}
public func b15<T: Known>(_ t: T) where T.A == Int {}
public func b16<T: Known, U: Q>(_ t: T, _ u: U) where U.A == T.A {}
public func b17<T: Known>(_ t: T) where T.B.B == T.A {}
public func b18<T: Sup>(_ t: T) where T.A: C {}
public func b19<T: Sup>(_ t: T) where T.A: D {}
public func b20<T: Sup>(_ t: T) where T.B: C {}
public func b21<T: Sup>(_ t: T) where T.B: AnyObject, T.A: AnyObject {}
public func b22<T: PCls>(_ t: T) where T: C {}
public func b23<T: PCls>(_ t: T) where T: D {}
public func b24<T: PCls>(_ t: T) where T: AnyObject {}
// concrete types
public func c01<T: Q, U: Q>(_ t: T, _ u: U) where T == Conf, U.A == T.A {}
public func c02<T: Q, U: Q>(_ t: T, _ u: U) where T.A == Conf, U.A == T.A {}
public func c03<T: Q, X, Y>(_ t: T, _ x: X, _ y: Y) where T.A == Box<X>, T.A == Box<Y> {}
public func c04<T: Q, U: Q>(_ t: T, _ u: U) where T.A == U.A, T.A == Box<U.B>, U.B == Int {}
public func c05<T: Q, U: Q>(_ t: T, _ u: U) where T.A == U, U.A == Int, U.B: P {}
public func c06<T: Q, U: Q, V: Q>(_ t: T, _ u: U, _ v: V) where T.A == U, U == V.A, V.A.A == Int {}
public func c07<T: Q, U: Q, V: Q>(_ t: T, _ u: U, _ v: V) where T.A == Int, U.A == T.A, V.A == U.A {}
public func c08<T, U, V>(_ t: T, _ u: U, _ v: V) where T == U, U == V {}
public func c09<T: P, U: P2>(_ t: T, _ u: U) where T == U {}
public func c10<T: Q, U: Q>(_ t: T, _ u: U) where T == U, T.A: P, U.B: P {}
public func c11<T: Q>(_ t: T) where T.A: Q, T.A.A == T.B, T.B: P, T.A.B == Int {}
public func c12<T: E<U>, U>(_ t: T, _ u: U) where U: P {}
public func c13<T: E<U>, U>(_ t: T, _ u: U) where U == Int {}
public func c14<T: C & AnyObject & P>(_ t: T) {}
public func c15<T: C, U: D>(_ t: T, _ u: U) where T == U {}
public func c16<S: Sequence, U: Sequence>(_ s: S, _ u: U) where S.Element == U.Element {}
public func c17<S: Collection, U: Collection>(_ s: S, _ u: U) where S.SubSequence == U.SubSequence {}
public func c18<S: Collection, U: Collection>(_ s: S, _ u: U) where S.SubSequence.Element == U.Iterator.Element {}
public func c19<S: Collection>(_ s: S) where S.Indices == Range<Int> {}
public func c20<S: RandomAccessCollection>(_ s: S) where S.Element: Collection, S.Element.Element: Hashable, S.Index: Hashable {}
public func c21<S: Collection>(_ s: S) where S.Element == (Int, S.Index) {}
public func c22<S: Collection>(_ s: S) where S.SubSequence == Array<Int>.SubSequence, S.Element == Int {}
public func c23<S: BidirectionalCollection & MutableCollection & RangeReplaceableCollection>(_ s: S) where S.Element: Comparable {}
public func c24<S: Collection>(_ s: S) where S.Element == [S.Index: S.SubSequence] {}
public func c25<T: Q, U: Collection>(_ t: T, _ u: U) where T.A == U.Element, T.B == U.Element {}
public func c26<T: Q, U: Sequence>(_ t: T, _ u: U) where U.Element == T {}
public func c27<T: Q, U: Sequence<T.A>>(_ t: T, _ u: U) {}
