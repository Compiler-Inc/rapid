public protocol P {}
public protocol P2 {}
public protocol Zed {}
public protocol Abe {}
public protocol K: AnyObject {}
public class C {}
public class CP: P {}
public protocol IP: P {}
public enum Outer { public protocol Inner {} ; public protocol Aa {} }
public protocol Q { associatedtype A; associatedtype B }
public protocol Qx { associatedtype A; associatedtype D }
public protocol Q2 { associatedtype A: Q; associatedtype N: Q2; associatedtype Z }
public protocol QC { associatedtype A: P }
public protocol QQ: Q { associatedtype E }
public func o01<T: Zed & Abe & P>(_ a: T) {}
public func o02<T: Outer.Inner & Zed>(_ a: T) {}
public func o03<T: Outer.Inner & Outer.Aa & Hashable>(_ a: T) {}
public func o04<T: Hashable & Zed & Sendable & Error & Abe>(_ a: T) {}
public func o05<T: Encodable & Decodable & Comparable>(_ a: T) {}
public func o06<T: C & Zed & Abe>(_ a: T) {}
public func o07<T: AnyObject & Zed & Abe>(_ a: T) {}
public func o08<T: Q, U: Zed>(_ a: T, _ u: U) where T.A: Abe, T: P, U: Abe {}
public func o09<T: Q>(_ a: T) where T.B: Zed, T.B: Abe, T.A: Zed {}
public func o10<T: Q>(_ a: T) where T.A: Abe, T.A: C {}
public func o11<T: Q>(_ a: T) where T.A: Abe, T.A: AnyObject {}
public func o12<T: Q2>(_ a: T) where T.Z: P, T.A.A: P, T.A.B: P, T.N.Z: P {}
public func o13<T: Q2, U: Q2>(_ a: T, _ u: U) where T.A.A: P, U.Z: P {}
public func o14<T: Q, U: Q>(_ a: T, _ u: U) where U.A: P, T.B: P, T.A == Int, U.B == Int {}
public func o15<T: Q, U: Q>(_ a: T, _ u: U) where T.A == U.A, T.B == U.B, T.A: P {}
public func o16<T: Q, U: Q, V: Q>(_ a: T, _ u: U, _ v: V) where T.A == U.A, U.A == V.A {}
public func o17<T: Q>(_ a: T) where T.A: Q, T.A.A: P, T.B: P {}
public func o18<T: Q>(_ a: T) where T.A: Q, T.A.A == Int, T.B == Int {}
// minimization
public func m01<T: CP & P>(_ a: T) {}
public func m02<T: C & AnyObject>(_ a: T) {}
public func m03<T: K & AnyObject>(_ a: T) {}
public func m04<T: IP & P>(_ a: T) {}
public func m05<T: QC>(_ a: T) where T.A: P {}
public func m06<T: Hashable & Equatable>(_ a: T) {}
public func m07<T: Error & Sendable>(_ a: T) {}
public func m08<T: Q>(_ a: T) where T.A == S, T.A: P {}
public func m09<T: Q, U: P>(_ a: T, _ u: U) where T.A == U, T.A: P {}
public func m10<T: Q, U>(_ a: T, _ u: U) where T.A == U, T.A: P {}
public func m11<T: Q>(_ a: T, _ u: T.A) where T.A == Int {}
public func m12<T: Q, U>(_ a: T, _ u: T.A, _ w: U) where T.A == U {}
public func m13<T: Q, U: Q>(_ a: T, _ u: U.A, _ w: U) where T.A == U.A {}
public func m14<T: Q, U: Q>(_ a: T, _ u: U.A, _ w: U) where T.A == U.A, U.A == Int {}
public func m15<T: K>(_ a: T) where T: C {}
public struct S: P {}
// protocol disambiguation of associated type names
public func d01<T: Q & Qx>(_ a: T) where T.D: P {}
public func d02<T: Q & Qx>(_ a: T) where T.B: P {}
public func d03<T: Q & Qx>(_ a: T) where T.A: P {}
public func d04<T: Q & P>(_ a: T) where T.A: P {}
public func d05<T: Q & P>(_ a: T, _ u: T.A) {}
public func d06<T: QQ>(_ a: T) where T.A: P {}
public func d07<T: QQ>(_ a: T) where T.E: P {}
public func d08<T: Q & P>(_ a: T) where T.A == Int {}
public func d09<T: Q & P, U: Q & P>(_ a: T, _ u: U) where T.A == U.A {}
public func d10<T: Q & P>(_ a: T) where T.A: AnyObject {}
public func d11<T: Q & P>(_ a: T, _ u: T.A, _ v: T.B, _ w: T.A) {}
public func d12<T: Q2 & P>(_ a: T, _ u: T.A.A) {}
public func d13<T: Q2>(_ a: T, _ u: T.A.A) where T.A: P {}
public func d14<T: Q2 & P>(_ a: T, _ u: T.A.A) where T.A: P, T.A.A: P {}
public func d15<T: Hashable & Sequence>(_ a: T) where T.Element: P {}
public func d16<T: Collection & Sendable>(_ a: T, _ u: T.Element) where T.Index: P {}
public func d17<T: Q & AnyObject>(_ a: T, _ u: T.A) {}
public func d18<T: Q & C>(_ a: T, _ u: T.A) {}
public func d19<T: Q & P>(_ a: T, _ u: T.A) where T.A: P {}
public func d20<T: BidirectionalCollection>(_ a: T, _ i: T.Index, _ e: T.Element) where T.Element: P {}
public func d21<T: IteratorProtocol>(_ a: T) where T.Element: P {}
