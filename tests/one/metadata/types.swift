// module: L
import Swift
@frozen public struct Own { var a: Int }
@frozen public enum OwnE { case a; case b(Int) }
public class OwnC {}
public class OwnG<T> {}
@frozen public struct G<T> { var t: T; @frozen public struct In { var u: T }; @frozen public struct InG<U> { var u: U } }
@frozen public struct Four<A: Hashable, B, C, D> { var a: A; var b: B; var c: C; var d: D }
@frozen public struct Two<A, B> { var a: A; var b: B }
public protocol P {}
public protocol Q: AnyObject {}
public protocol PA<X> { associatedtype X }
public protocol PB<X, Y> { associatedtype X; associatedtype Y }
public protocol PR<X>: PA { associatedtype X }
public protocol PO<X>: AnyObject { associatedtype X }
@frozen public enum E1: Error { case a }
