final class K39 {}; struct W39 { weak var w: K39? = nil; var i = 1 }; enum E39 { case w(W39), n }; enum F39 { case a(W39), b(Int), c }
func valuesTwoEnumWeakstruct() -> [Any] { [W39(), E39.w(W39()), E39.n, F39.b(1), F39.c] }
func typesTwoEnumWeakstruct() -> [Any.Type] { [E39.self, F39.self] }
