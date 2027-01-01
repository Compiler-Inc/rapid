class O { }
open class A { public var n: Int; init(o: O) { n = 1 }; init?(f: Int) { n = f }; init(t: Int) throws { n = t }; init(g: Int) { n = g } }
open class B: A {
  init(a: Int) { super.init(g: a) }
  override convenience init(o: O?) { self.init(a: o == nil ? 50 : 51) }
  public override convenience init(f: Int) { self.init(a: f + 60) }
  public override convenience init(t: Int) { self.init(a: t + 70) }
  func g() -> String { "B.g" }
  public func k() -> String { "B.k" }
}
func here() -> String { "\(B(o: nil).n) \(B(f: 1).n) \(B(t: 1).n) \(B(a: 1).g())" }
