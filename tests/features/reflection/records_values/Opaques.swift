protocol P78 {}; struct S78: P78 { var a = 1 }
func op78() -> some P78 { S78() }; struct H78 { var o: some P78 = S78() }
func valuesOpaques() -> [Any] { [op78(), H78()] }
func typesOpaques() -> [Any.Type] { [H78.self, type(of: op78())] }
