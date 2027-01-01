import Lib
func v(_ p: Pick) -> Int { switch p { case .one(let i): return i.v; case .two(let n): return -n; case .none: return 0 } }
func go() { var o = Outer(i: Inner(v: 4), n: 5); o.i.v += 1; o.n += 1; print(o.total(), v(pick(true)), v(pick(false)), v(.none)) }
go()
