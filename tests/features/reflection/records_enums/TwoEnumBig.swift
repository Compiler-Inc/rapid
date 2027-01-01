enum E35 { case a(Int, Int, Int, String), b(String, String), c(UInt8), d, e, f }
func valuesTwoEnumBig() -> [Any] { [E35.a(1, 2, 3, "x"), E35.b("p", "q"), E35.c(255), E35.d, E35.f] }
func typesTwoEnumBig() -> [Any.Type] { [E35.self] }
