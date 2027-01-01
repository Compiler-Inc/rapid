enum S29: String { case a, b = "B" }; enum I29: Int8 { case m = -1, n = 4 }
func valuesEnumRaw() -> [Any] { [S29.a, S29.b, I29.n] }
func typesEnumRaw() -> [Any.Type] { [S29.self, I29.self] }
