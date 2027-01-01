enum A26 { case a(UInt8), b(UInt16), c, d }; enum B26 { case x(String), y([Int]), z, w }; enum C26 { case one(Bool), two(Bool), three(Bool), f, g }
func valuesEnumMulti() -> [Any] { [A26.a(1), A26.b(2), A26.c, A26.d, B26.x("s"), B26.y([1]), B26.z, B26.w, C26.one(true), C26.three(false), C26.f, C26.g] }
func typesEnumMulti() -> [Any.Type] { [A26.self, B26.self, C26.self] }
