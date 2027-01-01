enum E31: Error { case a, b(Int), c(why: String) }; struct S31: Error { var code = 3 }; enum I31: Int, Error { case x = 7 }
func valuesErrors() -> [Any] { [E31.a, E31.b(1), E31.c(why: "w"), S31(), I31.x] }
func typesErrors() -> [Any.Type] { [] }
