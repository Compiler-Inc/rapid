// Found with random declarations: one name in several protocols, circles through what is said to be equal, superclasses.
public protocol P {}
public protocol Q { associatedtype A; associatedtype B }
public protocol QA: Q where A: Q {}
public protocol QR: Q { associatedtype C: QR }
public protocol QI: Q where A == Int {}
public protocol QE { associatedtype A }
public protocol QL { associatedtype N: QL where N.N == Self; associatedtype A }
public protocol K: AnyObject {}
public class CQ: Q { public typealias A = Int; public typealias B = String }
public class GQ<X>: Q { public typealias A = X; public typealias B = [X] }
public struct Box<X> {}
public struct Two<X, Y> {}
public protocol HasA: P { associatedtype X: QE; associatedtype A }
public protocol FromA: QE { associatedtype X: P; associatedtype A: QR }
public protocol BackQ: P { associatedtype X: QS; associatedtype A }
public protocol QS: Q where A == B {}
public protocol ToBack: K, BackQ { associatedtype X }
public protocol LongWay: Q { associatedtype X: ToBack }

// The same name in two protocols, and a superclass that knows one of them.
public func superA<T: HasA & Q>(_: T) where T: GQ<Int> {}
public func superB<T: QE & QR, U>(_: T, _: U) where T: GQ<[U]> {}
public func superC<T>(_: T) where T: GQ<T> {}
public func superD<T: QE & Q, U>(_: T, _: U) where T: GQ<U>, T.A == U, U: P {}
public func superE<T: K & P, U: Q>(_: T, _: U) where T: CQ, U.A == T {}

// What is written makes sense only through what is equal to it.
public func circleA<T: FromA & QR>(_: T) where T == T.A {}
public func circleB<T>(_: T) where T.X == T, T: LongWay {}
public func circleC<T: Q>(_: T) where T.B: FromA, T.B.A == T {}
public func circleD<T: QE>(_: T) where T.A: QA, T.A.A == T {}
public func circleE<T: Q, U: QA>(_: T, _: U) where T == U.A, U == T.A {}

// The rule for X is made before T is known to conform to QL.
public protocol Late: QL { associatedtype X: P }
public func late<T: Late>(_: T) where T.N.N == T.X, T: GQ<CQ>, T: Q {}

// A Self that is its own associated type, and names that a protocol declares again.
public protocol OwnSelf: Q where Self == Self.X { associatedtype X }
public protocol OwnA: QS where Self.A == Self, Self: QR { associatedtype X: QE; associatedtype A: QE }
public protocol OwnQ: QA where Self.A: QR, Self == Self.A { associatedtype X: QE; associatedtype A }
public protocol OwnG: QL { associatedtype X: QR; associatedtype A: Q }
public protocol Again: QA where Self.A: OwnG, Self: OwnG { associatedtype X: QR; associatedtype A }

// What says that T.A is a QL is U. That Same has equal associated types follows from the rest.
public protocol Same: QS { associatedtype X: QE }
public protocol Both: QR { associatedtype X: QA; associatedtype A: QL }
public func bothSame<T: QR, U: Both>(_: T.Type, _: U.Type) where T.A == U.A, U.A.A: Same {}

// X is there because T.B is T: this is no protocol that speaks of its Self.
public func throughEqual<T: QS>(_: T.Type) where T.X: Q, T.B == T, T.B: Both {}

// T.A is named through the protocol of T that inherits most, so T.X.A == T does not prove that T conforms to that.
public protocol RoundA: QS { associatedtype X; associatedtype A }
public protocol RoundB: QA, RoundA { associatedtype X: RoundB; associatedtype A: RoundC }
public protocol RoundC: Q, RoundB { associatedtype X: P }
public func namedRound<T: RoundB, U: QA>(_: T.Type, _: U.Type) where T.X.B == T, U: K {}
public func namedRound2<T, U: RoundB & QL>(_: T.Type, _: U.Type) where U.B: QA, U.N == U, U == U.X.B {}

// U.A is T.A, which T has from another protocol than U.
public func otherOwner<T: Q & P, U: QA, V: QL & Q>(_: T.Type, _: U.Type, _: V.Type) where U.A.A == U, U.A == T.A {}

// The rules of these end only if every one gets its turn.
public protocol Turn0: Q { associatedtype X: QA; associatedtype A }
public protocol Turn1: QR, Turn0 { associatedtype X: Turn3; associatedtype A }
public protocol Turn3: QR, Turn1 { associatedtype X: Turn4 }
public protocol Turn4: Q { associatedtype X: P }
public func turns<T: Turn1 & QS>(_: T.Type) where T.A: QL, T == T.X, T.X.B == T {}
public func turns3<T: Turn3, U: QR>(_: T.Type, _: U.Type) where T: Q, T.B == T {}

// The other way round.
public func turnA<T: QA, U: QL & P>(_: T, _: U) where U.N == T {}
public func turnB<T: QR, U: QL & QE>(_: T, _: U) where U.N == T {}
public func turnC<T: QL, U: QL, V: P>(_: T, _: U, _: V) where T.N == U, U.N == V {}

// Deep and in every order.
public func deepA<T: QR>(_: T) where T.C.C.C.C.A == Two<Box<T.C.A>, [T.B]>, T.C.C.A == T.A {}
public func deepB<V: Q, U: QA, T: QR>(_: T, _: U, _: V) where T.C.C: P, V.B: K, U.A.A: P, V.A == U.A.B, U.B == T.C.B {}
public func deepC<T: QL>(_: T) where T.N.N.N.A == T.A, T.N.A: P {}
public func deepD<A, B, C, D, E>(_: A, _: B, _: C, _: D, _: E) where E == D, D == C, C == B, B == A, E: P {}

public struct Outer<T: Q> {
    public struct Middle<U: QA> where U.A == T {
        public struct Inner<V> where V == T.A {
            public func inside<W: QR>(_: W) where W.C.A == V, W.A: P {}
        }
    }
}
extension Outer where T: QA, T.A == T.B {
    public func same<U>(_: U) where U == T.A.A {}
}
extension Outer.Middle where T == CQ {
    public func fixed<U: Q>(_: U) where U.A == T {}
}
extension QL where A: Q, N.A == A.A {
    public func along<U>(_: U) where U: Q, U.A == Self {}
}
extension Q where Self: K, A == Self {
    public func own() {}
}
public func packA<each T: Q, each U>(_: repeat each T, second: repeat each U) where repeat (each T).A == each U {}
public func packB<each T: QR>(_: repeat each T) where repeat (each T).C.A: P {}
public func inverseA<T: ~Copyable, U: Q>(_: borrowing T, _: U) where U.A: P {}
