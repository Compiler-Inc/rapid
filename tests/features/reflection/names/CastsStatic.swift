protocol P24 { var n: Int { get } }; struct S24: P24 { var n = 1 }; class C24 {}; class D24: C24, P24 { var n = 2 }
func isP24<T>(_ t: T) -> Bool { t is any P24 }
func asT24<T, U>(_ t: T, _: U.Type) -> U? { t as? U }
func force24<T>(_ t: Any) -> T { t as! T }
func runCastsStatic() {
  print(isP24(S24()), isP24(C24()), isP24(D24()), isP24(D24() as C24), isP24(Optional(S24())), isP24(3))
  let a: any P24 = S24(); print((a as? S24)?.n ?? 0, a is D24, a as? AnyObject == nil, (a as? any P24 & AnyObject) == nil)
  let c: C24 = D24(); print((c as? any P24)?.n ?? 0, c as? D24 === c, (c as! any P24).n)
  let i: Int? = nil, j: Int? = 5
  print(asT24(i, Int?.self) as Any, asT24(j, Int.self) as Any, asT24(i, Any.self) as Any, asT24(j, Int??.self) as Any, asT24(7, Int?.self) as Any, i as? Any as Any)
  let f: Int = force24(3), g: Int? = force24(3), h: [any P24] = force24([S24()]); print(f, g as Any, h.count)
  let t: (Any, Any) = (1, "a"); print(t as? (Int, String) as Any)
  switch a { case let s as S24 where s.n == 1: print("S24"); case is D24: print("D24"); default: print("?") }
}
