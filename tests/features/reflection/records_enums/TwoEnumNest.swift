enum In37 { case a(Bool), b, c }; enum Out37 { case x(In37), y(In37), z }; enum Tup37 { case t(Int32, Bool), u(Int8, In37), w }; enum Dbl37 { case d(Double), e(Float), f }
func valuesTwoEnumNest() -> [Any] { [Out37.x(.a(true)), Out37.y(.c), Out37.z, Tup37.t(1, false), Tup37.u(2, .b), Tup37.w, Dbl37.d(1.5), Dbl37.e(2), Dbl37.f] }
func typesTwoEnumNest() -> [Any.Type] { [In37.self, Out37.self, Tup37.self, Dbl37.self, Out37?.self, In37??.self] }
