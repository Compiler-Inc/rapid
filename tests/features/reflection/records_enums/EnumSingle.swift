enum A30 { case a(String), b, c }; enum B30 { case v(Bool), w }; enum C30 { case o(AnyObject), n, m }
func valuesEnumSingle() -> [Any] { [A30.a("x"), A30.c, B30.v(true), B30.w, C30.m] }
func typesEnumSingle() -> [Any.Type] { [A30.self, B30.self, C30.self] }
