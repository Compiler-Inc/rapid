public protocol P {}
public protocol P2: P {}
public protocol Q { associatedtype A; associatedtype B }
public protocol Loop { associatedtype Next: Loop where Next.Next == Self; associatedtype V }
public protocol Tri { associatedtype N: Tri where N.N.N == Self; associatedtype V }
public class C {}
public class CQ: Q { public typealias A = Int; public typealias B = String }
public class GQ<X>: Q { public typealias A = X; public typealias B = [X] }
public class SubGQ: GQ<Int> {}
public struct Box<X> {}
extension Box: P where X: P {}
extension Box: Q where X: Q { public typealias A = X.A; public typealias B = Box<X.B> }
extension Box: Equatable where X: Equatable {}
public func a01<T: Loop, U: Loop>(_ t: T, _ u: U) where U.Next == T {}
public func a02<T: Loop, U>(_ t: T, _ u: U) where U == T.Next {}
public func a03<T: Loop, U: Loop, V: Loop>(_ t: T, _ u: U, _ v: V) where T.Next == U, U.Next == V {}
public func a04<T: Tri, U: Tri>(_ t: T, _ u: U) where T.N == U {}
public func a05<T: Tri, U: Tri>(_ t: T, _ u: U) where T.N.N == U {}
public func a06<T: Tri>(_ t: T) where T.N.N == T {}
public func a07<T: Tri, U: Tri>(_ t: T, _ u: U) where T.N.V == U.N.N.V {}
public func b01<T: Q, U>(_ t: T, _ u: U) where T.A == [U], T.A: Equatable {}
public func b02<T: Q, U>(_ t: T, _ u: U) where T.A == Box<U>, T.A: P {}
public func b03<T: Q, U: Q>(_ t: T, _ u: U) where T.A == Box<U>, T.A: Q {}
public func b04<T: Q, U>(_ t: T, _ u: U) where T.A == Box<U>, T.A: Q, T.A.A == Int {}
public func b05<T: Q, U>(_ t: T, _ u: U) where T.A == Box<Box<U>>, T.A: P {}
public func b06<T: Q, U: Q>(_ t: T, _ u: U) where T.A == Box<U.A>, U.B == T.A, T.B == U.B {}
public func b07<T: Q>(_ t: T) where T.A: Q, T.A.A: Q, T.A == T.A.A {}
public func b08<T: Q>(_ t: T) where T.A == Box<T.B>, T.B: P, T.A: P {}
public func c01<T: CQ>(_ t: T) where T: Q {}
public func c02<T: CQ, U: Q>(_ t: T, _ u: U) where U.A == T.A {}
public func c03<T: GQ<U>, U>(_ t: T, _ u: U) where T.A: P {}
public func c04<T: GQ<U>, U: P>(_ t: T, _ u: U) where U: P2 {}
public func c05<T: Q, U>(_ t: T, _ u: U) where T.A: GQ<U>, T.A.A == Int {}
public func c06<T: Q>(_ t: T) where T.A: GQ<Int>, T.A: SubGQ {}
public func c07<T: Q, U: Q>(_ t: T, _ u: U) where T.A: C, U.A == T.A, U.A: C {}
public func c08<T: Q, U: Q>(_ t: T, _ u: U) where T.A: GQ<Int>, U.A == T.A, U.A: SubGQ {}
public func d01<S: StringProtocol>(_ s: S) where S.SubSequence == Substring {}
public func d02<S: StringProtocol>(_ s: S) where S.Element: Hashable, S.Index: Comparable {}
public func d03<I: BinaryInteger>(_ i: I) where I.Magnitude == I {}
public func d04<I: FixedWidthInteger>(_ i: I) where I.Magnitude: UnsignedInteger, I.Stride: SignedInteger {}
public func d05<I: FixedWidthInteger & SignedInteger>(_ i: I) where I.Stride == Int {}
public func d06<F: BinaryFloatingPoint>(_ f: F) where F.RawSignificand: FixedWidthInteger {}
public func d07<F: BinaryFloatingPoint>(_ f: F) where F.Magnitude == F, F.Stride == F {}
public func d08<C: RandomAccessCollection>(_ c: C) where C.Index == Int, C.Indices == Range<Int> {}
public func d09<C: RandomAccessCollection>(_ c: C) where C.Index: Strideable, C.Index.Stride == Int {}
public func d10<C: RandomAccessCollection>(_ c: C) where C.Index: Strideable, C.Index.Stride: SignedInteger, C.Indices == Range<C.Index> {}
public func d11<C: Collection>(_ c: C) where C.Element: Collection, C.Element.Element: Collection, C.Element.Element.Element == C.Index {}
public func d12<C: Collection, D: Collection>(_ c: C, _ d: D) where C.Element == D, D.Element == C.Index {}
public func d13<C: Collection>(_ c: C) where C.Indices.Indices.Indices: RandomAccessCollection {}
public func d14<C: Collection>(_ c: C) where C.SubSequence.SubSequence.Indices.Element: Hashable {}
public func d15<C: Collection>(_ c: C) where C.Element == String, C.SubSequence: Hashable {}
public func d16<C: Collection>(_ c: C) where C.Element == C {}
public func d17<S: Sequence, C: Collection>(_ s: S, _ c: C) where S.Iterator == C.Iterator {}
public func d18<S: SetAlgebra & OptionSet>(_ s: S) where S.RawValue: FixedWidthInteger {}
public func d19<C: Clock>(_ c: C) where C.Duration == C.Instant.Duration {}
public func d20<K, V, C: Collection>(_ c: C) where C.Element == (key: K, value: V), K: Hashable {}
public func e01<T: Q, U: Q, V: Q, W: Q>(_ t: T, _ u: U, _ v: V, _ w: W) where T.A == V.A, U.A == W.A, U.A == V.A {}
public func e02<T: Q, U: Q, V: Q, W: Q>(_ t: T, _ u: U, _ v: V, _ w: W) where T.A == V.B, V.A == W.A, W.B == U.A, U.A == T.A {}
public func e03<T: Q, U, V, W>(_ t: T, _ u: U, _ v: V, _ w: W) where T.A == V, T.B == W, V == W, W == U {}
public func e04<T: Q, U: Q>(_ t: T, _ u: U) where T.A == (U.A) -> U.B, T.B == U.A, U.A: P2, U.A: P {}
public func e05<A: Q, B: Q, C: Q, D: Q, E: Q, F: Q>(_ a: A, _ b: B, _ c: C, _ d: D, _ e: E, _ f: F) where A.A == B.A, C.A == D.A, E.A == F.A, A.B == F.B, B.A: P, D.A: P2, F.B: Hashable {}
public protocol R1 { associatedtype X: Collection where X.Element == Y; associatedtype Y: Hashable }
public protocol R2: R1 where X: RandomAccessCollection, X.Index == Int { associatedtype Z: R1 where Z.X == X }
public protocol R3: R2 where Z: R3, Y == String {}
public func f01<T: R2>(_ t: T) where T.Z.Y: P {}
public func f02<T: R3>(_ t: T) where T.Z.Z.X: MutableCollection {}
public func f03<T: R3, U: R1>(_ t: T, _ u: U) where U.X == T.X {}
public func f04<T: R1>(_ t: T) where T.X.Index: Strideable, T.X.SubSequence == T.X {}
