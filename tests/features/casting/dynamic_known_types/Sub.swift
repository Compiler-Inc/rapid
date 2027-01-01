class C { var v = 1 }; final class D: C { var w = 2 }; struct S { var a = 1 }
func f(_ c: C) -> Int { switch c { case let d as D: return d.w; case is C: return 0 } }
func g(_ x: Any) -> String { switch x { case let i as Int where i > 3: return "big"; case is Int: return "int"; case let s as String: return s; case let s as S: return "S\(s.a)"; case let (a, b) as (Int, Int): return "\(a + b)"; case let f as () -> Int: return "f\(f())"; case Optional<Any>.none: return "nil"; default: return "?" } }
func h(_ x: Any) -> Int { let c = x as! C; return c.v }
