public protocol P {}
public protocol P2: P {}
public protocol Q { associatedtype A; associatedtype B }
public protocol Tree { associatedtype Leaf: LeafOf where Leaf.Owner == Self; associatedtype V }
public protocol LeafOf { associatedtype Owner: Tree where Owner.Leaf == Self; associatedtype W where W == Owner.V }
public protocol M1 { associatedtype X: M2 where X.Y == Self; associatedtype K: P where K == X.K }
public protocol M2 { associatedtype Y: M1 where Y.X == Self; associatedtype K: P where K == Y.K }
public protocol N1 { associatedtype X: N2; associatedtype K: P }
public protocol N2 { associatedtype Y: N1 where Y.K: P2; associatedtype L }
public protocol Refine: Q where A: P2, B == A {}
public protocol Refine2: Refine { associatedtype A: P }
public protocol Same2: Q { associatedtype C where C == A }
public protocol Self1 { associatedtype S: Self1 where S.S == S; associatedtype T: Self1 where T.S == S }
public protocol Self2: Self1 where S == T {}
public protocol Self3: Self1 where T: Self2 {}
public protocol Cls: AnyObject { associatedtype D: AnyObject }
public protocol Inv: ~Copyable { associatedtype E: ~Copyable; associatedtype F: ~Copyable, P3 }
public protocol P3: ~Copyable {}
public class K {}
public class KQ: Q { public typealias A = Int; public typealias B = K }
public protocol SupQ: Q where A: K, B == Int {}
public protocol CollOf: Collection where Element: Q, Element.A == Index {}
public protocol CollSelf: Collection where SubSequence == Self {}
public protocol CollIdx: RandomAccessCollection where Index == Int, Indices == Range<Int> {}
public func a01<T: Tree>(_ t: T) where T.Leaf.Owner.Leaf.W: P {}
public func a02<T: Tree, U: LeafOf>(_ t: T, _ u: U) where T.Leaf == U {}
public func a03<T: Tree, U: LeafOf>(_ t: T, _ u: U) where U.Owner == T {}
public func a04<T: M1>(_ t: T) where T.X.Y.K: P2 {}
public func a05<T: M1, U: M2>(_ t: T, _ u: U) where T.K == U.K {}
public func a06<T: N1>(_ t: T) where T.X.Y.K: P2, T.X.Y.X.L: P {}
public func a07<T: Refine>(_ t: T) where T.B: P {}
public func a08<T: Refine2>(_ t: T) where T.A == T.B {}
public func a09<T: Same2>(_ t: T) where T.C: P {}
public func a10<T: Same2>(_ t: T) where T.C == Int, T.A == Int {}
public func a11<T: Self2>(_ t: T) where T.S: P {}
public func a12<T: Self3>(_ t: T) where T.T.T.T: P {}
public func a13<T: Self1, U: Self1>(_ t: T, _ u: U) where T.S == U.S, T.T.S == U.T.T.S {}
public func b01<T: SupQ>(_ t: T) where T.A: P {}
public func b02<T: Cls>(_ t: T) where T.D: K {}
public func b03<T: CollOf>(_ t: T) where T.Element.A == Int {}
public func b04<T: CollSelf>(_ t: T) where T.SubSequence.SubSequence.Element == Int {}
public func b05<T: CollIdx>(_ t: T) where T.SubSequence.Index == Int, T.Indices.Indices.Element: Hashable {}
public func b06<T: CollIdx, U: CollSelf>(_ t: T, _ u: U) where T.SubSequence == U {}
public func c01<each T: Q, each U: Q>(_ t: repeat each T, u: repeat each U) where repeat (each T).A == (each U).A {}
public func c02<each T: Collection>(_ t: repeat each T) where repeat (each T).Element: Hashable, repeat (each T).SubSequence == each T {}
// c03: the stock compiler does not support a pack of equal types
public func c04<each T, each U, each V>(_ t: repeat (each T, each U), v: repeat (each U, each V)) {}
public func d01<T: ~Copyable, U: P>(_ t: borrowing T, _ u: U) where T: P3 {}
public func d02<T: Inv>(_ t: T) where T.E: Copyable {}
public func d03<T: Inv & ~Copyable>(_ t: borrowing T) where T.F: ~Copyable {}
public func d04<T: Inv & ~Copyable, U>(_ t: borrowing T, _ u: U) where T.F == U {}
public protocol Source { associatedtype Output: Stable }
public protocol Stable: Source where Output == Self { associatedtype Item: Atom }
public protocol Atom: Stable where Item == Self {}
