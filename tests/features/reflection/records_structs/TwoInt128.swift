struct Big64 { var h: Int128 = 5; var i: UInt128 = 6 }
func valuesTwoInt128() -> [Any] { [Big64().h] }
func typesTwoInt128() -> [Any.Type] { [Big64.self] }
