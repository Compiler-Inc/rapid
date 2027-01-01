nonisolated(unsafe) public var log: [String] = []
public final class Ref {
  nonisolated(unsafe) public static var live = 0
  public var n: Int
  public var next: Ref?
  public init(_ n: Int) { self.n = n; Ref.live += 1 }
  deinit { Ref.live -= 1 }
}
public struct In { public var x: Int; public var r: Ref; public var name: String }
public struct S { public var i: In; public var j: In; public var o: In?; public var list: [In]; public var ref: Ref }
public struct Bad: Error { public init() {} }
public func note<T>(_ s: String, _ t: T) -> T { log.append(s); return t }
public func bump(_ n: inout Int) { log.append("bump \(n)"); n += 100 }
public func risky(_ n: inout Int, _ fail: Bool) throws { n += 1; if fail { throw Bad() } }
public func replace(_ s: inout S, _ k: KeyPath<S, Int>) -> KeyPath<S, Int> { log.append("replace"); s.i = In(x: 999, r: Ref(999), name: "replaced"); return k }
public func same(_ s: inout S, _ k: WritableKeyPath<S, Int>) -> WritableKeyPath<S, Int> { log.append("same"); s.i.x += 1000; return k }
public func swapBoth(_ a: inout Int, _ b: inout String) { a += b.utf8.count; b += "\(a)" }
@dynamicMemberLookup public struct Lens<V> {
  public var v: V
  public init(_ v: V) { self.v = v }
  public subscript<P>(dynamicMember k: KeyPath<V, P>) -> Lens<P> { Lens<P>(v[keyPath: k]) }
}
@dynamicMemberLookup public final class Proxy<V> {
  public var v: V
  public init(_ v: V) { self.v = v }
  public subscript<P>(dynamicMember k: WritableKeyPath<V, P>) -> P { get { v[keyPath: k] } set { v[keyPath: k] = newValue } }
}
