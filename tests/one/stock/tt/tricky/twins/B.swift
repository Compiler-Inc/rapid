private let factor = 2.5
private struct Entry { var n = 1.5 }
private enum Kind { case one, two }
struct Holder { private var hidden = 1; func h() -> Int { hidden } }
func b() -> Double { let e = Entry(); _ = Kind.two; return e.n * factor }
func local() -> Int { struct L { var x = 1 }; return L().x }
func local(_ i: Int) -> Int { struct L { var y = 1 }; return L().y }
func fine() -> Int { 3 }
