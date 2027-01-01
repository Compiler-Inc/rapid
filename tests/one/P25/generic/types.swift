public protocol Shape { var sides: Int { get }; var name: String { get set } }
public struct Square: Shape { public var sides: Int { 4 }; public var name: String }
public struct Box<T> {
  public var first: Int8
  public var t: T
  public var last: Int
  public var count: Int { last + 1 }
  public subscript(at i: Int) -> T { get { t } set { t = newValue; last = i } }
}
public class GBox<T> {
  public final var a: Int8 = 1
  public final var t: T
  public final var n: Int = 3
  public var open: Int = 4
  public init(_ t: T) { self.t = t }
}
public final class Sub<T>: GBox<[T]> {
  public var q: T
  public init(q: T) { self.q = q; super.init([q]) }
}
public struct Point { public var x: Int; public var y: Int }
@dynamicMemberLookup public struct Lens<Value> {
  public var value: Value
  public subscript<Part>(dynamicMember path: WritableKeyPath<Value, Part>) -> Part {
    get { value[keyPath: path] }
    set { value[keyPath: path] = newValue }
  }
}
