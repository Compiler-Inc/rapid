indirect enum L25 { case leaf(Int), node(L25, L25), end }; enum M25 { indirect case r(M25, n: Int); case s(String), t }
func valuesEnumIndirect() -> [Any] { [L25.node(.leaf(1), .end), M25.r(.s("a"), n: 1), M25.t] }
func typesEnumIndirect() -> [Any.Type] { [L25.self, M25.self] }
