struct G45<T> { var t: T }; extension G45 where T: Equatable { struct E { var e: T }; enum F { case a(T), b } }
func valuesGenericExtReq() -> [Any] { [G45<Int>.E(e: 1), G45<String>.F.a("x")] }
func typesGenericExtReq() -> [Any.Type] { [G45<Int>.E.self, G45<String>.F.self] }
