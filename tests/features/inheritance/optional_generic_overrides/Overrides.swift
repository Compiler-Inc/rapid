class O { let n = 5 }
class A<T: AnyObject> {
  func a(_ x: T) -> Int { 1 }
  func b() -> T? { nil }
  func c(_ x: T.Type) -> Int { 2 }
}
class B<T: AnyObject>: A<T> {
  let t: T
  init(_ t: T) { self.t = t }
  override func a(_ x: T?) -> Int { x == nil ? 10 : 11 }
  override func b() -> T { t }
  func own() -> String { "B.own" }
}
class D: A<O> {
  override func a(_ x: O?) -> Int { x == nil ? 20 : 21 }
  override func b() -> O { O() }
  func own() -> String { "D.own" }
}
func here(_ b: B<O>, _ d: D) -> String { "\(b.a(nil)) \(b.b().n) \(b.own()) \(d.a(nil)) \(d.b().n) \(d.own())" }
