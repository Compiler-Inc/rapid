protocol P25 {}; struct S25: P25, Hashable { var a = 1 }; class C25: P25 {}; final class D25: C25 {}
enum E25: Int, P25 { case a = 1 }
func c25<T>(_ x: Any, _ t: T.Type) -> String { (x as? T).map { "\($0)" } ?? "nil" }
func runCastsValues() {
  let xs: [Any] = [1, S25(), C25(), D25(), E25.a, "s", Optional(3) as Any, Optional<Int>.none as Any, [1, 2], ["a": 1], (1, 2), { 1 } as () -> Int, S25.self, D25.self, 1.5, Set([1])]
  for x in xs { print(c25(x, Int.self), c25(x, (any P25).self), c25(x, C25.self), c25(x, AnyObject.self) == "nil", c25(x, Int?.self), c25(x, [Any].self), c25(x, [String: Any].self), c25(x, AnyHashable.self), c25(x, (Int, Int).self), c25(x, (() -> Int).self), c25(x, Any.Type.self), c25(x, C25.Type.self), c25(x, (any P25.Type).self), c25(x, Set<AnyHashable>.self), c25(x, String.self), c25(x, E25.self)) }
}
