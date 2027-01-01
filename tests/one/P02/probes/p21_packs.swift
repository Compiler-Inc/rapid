public protocol P {}
public class C {}
public protocol Q { associatedtype A; associatedtype B }
public struct G<X> {}
public func q01<each T, each U, each V>(_ a: repeat (each T, each U), b: repeat (each U, each V)) {}
public func q02<each T, each U, each V, each W>(_ a: repeat (each T, each V), b: repeat (each U, each W)) {}
public func q03<each T: Q, each U>(_ a: repeat ((each T).A, each U)) {}
public func q04<each T: Q, each U: Q>(_ a: repeat ((each T).A, (each U).B)) {}
// q05: a pack and a concrete type cannot be made equal in the stock compiler either
// q06: a pack and a concrete type cannot be made equal in the stock compiler either
// q07: a pack and a concrete type cannot be made equal in the stock compiler either
public func q08<each T, each U>(_ a: repeat each T, u: repeat each U) where repeat each T == each U {}
public func q09<each T: P, each U: C>(_ a: repeat (each T, each U)) {}
public func q10<S, each T, U, each V: P>(_ s: S, _ a: repeat (each T, each V), u: U) where U: P, S: P {}
