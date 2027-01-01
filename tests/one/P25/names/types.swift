public protocol P { var p: Int { get set } }
public protocol Q { var q: Int { get set } }
public protocol R: P {
  associatedtype Item: Hashable
  func f()
  var first: Item { get set }
  static var kind: Int { get }
  var last: Item { get }
}
public struct Box<T> {
  public var t: T
  public var count: Int { "\(T.self)".utf8.count }
}
extension Box where T: P { public var inner: Int { t.p } }
public struct Outer<A> {
  public struct Inner<B: P> {
    public var a: A
    public var b: B
    public var n: Int
    public var both: String { "\(a) \(b.p) \(n)" }
    public subscript(k: String) -> A { get { a } set { a = newValue; n += k.utf8.count } }
  }
  public var inner: Inner<One>
}
public struct One: P, Q, R {
  public var p: Int
  public var q: Int { get { p * 2 } set { p = newValue / 2 } }
  public func f() {}
  public var first: String { get { "first \(p)" } set { p = newValue.utf8.count } }
  public static var kind: Int { 7 }
  public var last: String { "last \(p)" }
  public init(_ p: Int) { self.p = p }
}
public struct Many<A: P, B: P, C: P, D: P, E, F> {
  public var a: A
  public var f: F
  public var n: Int
  public var all: String { get { "\(A.self) \(E.self) \(F.self) \(n)" } set { n = newValue.utf8.count } }
  public subscript(k: String) -> F { get { f } set { f = newValue; n += k.utf8.count } }
}
public struct Fun<T> { public var f: (T) -> T; public var n: Int }
