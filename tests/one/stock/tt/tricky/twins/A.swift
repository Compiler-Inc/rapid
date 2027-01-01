private let factor = 2
private struct Entry { var n = 1 }
private enum Kind { case one, two }
func a() -> Int { var e = Entry(); e.n += factor; let k = Kind.one; switch k { case .one: return e.n; case .two: return 0 } }
