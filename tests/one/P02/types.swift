// What test_types.c asks about.
public protocol P {}
public protocol P2: P {}
public protocol Q { associatedtype A; associatedtype B }
public protocol QP: Q where A: P {}
public protocol Prim<A, B>: Q {}
public protocol Bound: AnyObject {}
@objc public protocol Obj {}
public protocol Node { associatedtype Next: Node where Next.Next == Self; associatedtype V }
public class C {}
public class D: C, P {}
public class E<X>: D, Q { public typealias A = X; public typealias B = [X] }
public class F: E<Int> {}
public final class OnlyBound: Bound {}
public struct S: P, Q { public typealias A = Int; public typealias B = String }
public struct Box<X> {}
extension Box: P where X: P {}
extension Box: Q where X: Q { public typealias A = X.A; public typealias B = Box<X.B> }
public struct Outer<T> { public struct Inner<U> {}; public struct Plain {} }
public struct Pair<T: Q, U: P> {}
public struct Many<each T> {}
public struct Unique: ~Copyable {}
public enum Holder<T: ~Copyable>: ~Copyable {}
extension Holder: Copyable where T: Copyable {}
public actor Act {}
public func two<T: Q, U>(_ t: T, _ u: U) where T.A == U {}
public func seq<T: Collection>(_ t: T) where T.Element: P {}
public func packs<each T: Q>(_ t: repeat each T) {}
public func nodes<T: Node>(_ t: T) {}
public func cls<T: E<Int>>(_ t: T) {}
public func bound<T: Bound>(_ t: T) {}
public func plain<T>(_ t: T) {}
public enum Choice<T: Q> { case none, one(T), two(T, x: T.A), named(y: Int) }
public class Base<T> { public var value: T; public var many: [T] }
public class Derived: Base<String> { public var own: Int }
public protocol HasV { associatedtype V; var v: V { get } }
public struct Has: HasV { public typealias V = Int }
public struct `odd name` {}
@globalActor public actor Star {}
public func some(_ x: Int) -> some Q {}
public func wrapped<T: Q>(_ t: T) -> some Prim<T.A, Int> {}
public class LoopA: LoopB {}
public class LoopB: LoopA {}
public class LoopT<T>: LoopT<[T]> {}
public class Twice<X, Y>: Q { public typealias A = X; public typealias B = (Y, Y) }
public protocol HasTwo: Q { associatedtype C: Q; associatedtype D }
public func noEnd<T: HasTwo>(_ t: T) where T.C: Twice<T.D, T.A>, T.D == (T.B, T.B), T.B == T.C.A, T.A == [T.B] {}
public class UnderLoop: LoopA {}
public func looped<T: LoopA>(_ t: T) {}
public protocol Inner { associatedtype Leaf: Equatable }
public protocol HasPart { associatedtype Part: Inner }
public protocol Codec { associatedtype Value; associatedtype Packed = [Int] }
public func outer<O: HasPart>(_ a: O) {}
public func codec<C: Codec>(_ a: C) {}
public func gen<U: Q>(_ t: U, _ a: U.A) -> U.B { gen(t, a) }
public protocol Ring: AnyObject { associatedtype Next: Ring2 }
public protocol Ring2 { associatedtype Part: Ring3 }
public protocol Ring3: P { associatedtype Item where Item == any Ring }
public func ring<T: Ring>(_ t: T) {}
