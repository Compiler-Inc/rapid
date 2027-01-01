public class A { var n: Int; required init(x: Int) { n = x } }
public class B: A {
  init(a: Int) { super.init(x: a) }
  public required convenience init(x: Int) { self.init(a: x + 100) }
  func g() -> String { "B.g" }
}
public class C: A {
  init(a: Int) { super.init(x: a) }
  required convenience init(x: Int) { self.init(a: x + 200) }
  func g() -> String { "C.g" }
}
func make(_ t: A.Type) -> Int { t.init(x: 1).n }
