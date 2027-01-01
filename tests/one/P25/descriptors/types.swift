public struct S {
  public var a: Int
  public internal(set) var b: Int
  public private(set) var c: String
  public let d: Int
  public var e: Int { get { a } }
  public internal(set) var f: Int { get { a } set { a = newValue } }
  public fileprivate(set) var g: Int { get { a } set { a = newValue } }
  public internal(set) var h: Int { didSet { a += 1 } }
  public internal(set) var fn: () -> Int
  internal var hidden: Int
}
public struct G<T> {
  public var a: T
  public internal(set) var b: T
  public internal(set) var f: Int { get { 1 } set {} }
  public internal(set) var t: T { get { a } set { a = newValue } }
}
public class C {
  public init() {}
  public internal(set) var v: Int = 1
  public final internal(set) var w: Int = 1
  public internal(set) final weak var k: C?
  public private(set) var p: Int { get { 1 } set {} }
  public final let l: Int = 1
  public final internal(set) var fn: () -> Int = { 1 }
}
public final class D: C {
  public internal(set) var own: String = ""
  public private(set) var act: () -> Int = { 2 }
}
public class H<T: Hashable> {
  public init(_ t: T) { v = t; w = t }
  public internal(set) var v: T
  public final internal(set) var w: T
}
public struct N { public internal(set) var z: Int { get { 1 } set {} } }
