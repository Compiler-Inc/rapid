struct L7 { lazy var v: Int = 3; var k = 2 }; final class LC7 { lazy var v: String = "q"; var k = 2 }
func valuesLazies() -> [Any] { let c = LC7(); let d = LC7(); _ = d.v; return [L7(), c, d] }
func typesLazies() -> [Any.Type] { [L7.self, LC7.self] }
