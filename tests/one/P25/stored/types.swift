public struct Inner { public var b: Int; public var name: String }
public struct S {
  public var a: Int8
  public var i: Int
  public let k: Int
  public var o: Inner?
  public var n: Inner
  public var t: (Int, String)
}
public class Base {
  public final var w: Int = 7
  public final let z: String = "z"
  public final var s: S
  public init(_ s: S) { self.s = s }
}
public class Derived: Base { public final var extra: String = "extra" }
public struct Box<T> { public var first: Int8; public var t: T; public var last: Int }
public final class GBox<T> {
  public var a: Int8 = 1
  public var t: T
  public var n: Int = 3
  public init(_ t: T) { self.t = t }
}
public func bump(_ n: inout Int) { n += 100 }
