class O { class var n: Int { 5 }; var m: Int { 1 } }
class P: O { override class var n: Int { 6 }; override var m: Int { 2 } }
class A {
  func c(_ x: P.Type) -> Int { 3 }
  func d() -> O { O() }
  func e() -> O? { nil }
  func f() throws -> O? { nil }
  func g() async -> O? { nil }
  var h: O? { nil }
  func j(_ x: O) -> [O] { [x] }
}
class B: A {
  override func c(_ x: P.Type?) -> Int { x == nil ? 15 : 16 }
  override func d() -> P { P() }
  @discardableResult override func e() -> P { P() }
  override func f() -> P { P() }
  override func g() async -> P { P() }
  override var h: P { P() }
  func own() -> String { "B.own" }
}
func here(_ b: B) async -> String { let g = await b.g().m; b.e(); _ = b.d(); let k: O = b.d(); let l: O? = b.e(); return "\(b.c(nil)) \(b.d().m) \(b.e().m) \(b.f().m) \(g) \(b.h.m) \(k.m) \(l!.m) \(b.own())" }
