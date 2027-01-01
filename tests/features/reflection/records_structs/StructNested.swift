struct N57 { struct I { enum K { case a, b } ; var k = K.b }; var i = I() ; final class C { var v = 1 }; var c = C() }
extension N57 { struct X { var a = 1 } }
func valuesStructNested() -> [Any] { [N57(), N57.X()] }
func typesStructNested() -> [Any.Type] { [N57.self, N57.I.self, N57.I.K.self, N57.C.self, N57.X.self] }
