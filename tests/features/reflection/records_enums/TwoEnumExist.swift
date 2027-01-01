enum E36 { case a(Any), b((any Error)), c((Any, Int)), d; indirect case i(E36) }; enum F36 { case o(Int?), p(Int??), q }
func valuesTwoEnumExist() -> [Any] { [E36.a(1), E36.c(("x", 2)), E36.d, E36.i(.d), F36.o(nil), F36.o(2), F36.p(.some(nil)), F36.q] }
func typesTwoEnumExist() -> [Any.Type] { [E36.self, F36.self] }
