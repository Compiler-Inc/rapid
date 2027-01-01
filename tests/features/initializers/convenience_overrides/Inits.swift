class A { var n: Int; init(x: Int) { n = x }; init(y: Int) { n = y }; required init(r: Int) { n = r } }
class B: A {
  init(a: Int) { super.init(x: a) }
  required init(r: Int) { super.init(r: r) }
  override convenience init(x: Int) { self.init(a: x + 100) }
  override convenience init(y: Int?) { self.init(a: y ?? 7) }
  func g() -> String { "B.g" }
}
class CC: B {
  init(q: Int) { super.init(a: q + 1000) }
  required init(r: Int) { super.init(r: r) }
  convenience init(x: Int) { self.init(q: x + 200) }
  func h() -> String { "C.h" }
}
class F: B { init(f: Int) { super.init(a: f) }; required init(r: Int) { super.init(r: r) }; required init(y: Int?) { super.init(a: 900) }; required init(x: Int) { super.init(a: 901) }; func h() -> String { "F.h" } }
class D: B {
  init(d: Int) { super.init(a: d) }
  required init(r: Int) { super.init(r: r) }
  init(x: Int) { super.init(a: x + 300) }
  func h() -> String { "D.h" }
}
func here() -> String { "\(B(x: 1).n) \(B(y: nil).n) \(CC(x: 1).n) \(D(x: 1).n) \(F(x: 1).n) \(F(y: 1).n) \(F(f: 1).h()) \(CC(q: 1).h()) \(D(d: 1).h())" }
