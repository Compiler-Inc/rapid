struct Out23 { protocol In {}; struct S: In { var a = 1 } }
func valuesProtocolNested() -> [Any] { [Out23.S()] }
func typesProtocolNested() -> [Any.Type] { [(any Out23.In).self, Out23.S.self] }
