enum E27 { case none, one(Int), two(a: Int, b: String), four((Int, Int)), fn(() -> Void), last }
func valuesEnumPayload() -> [Any] { [E27.none, E27.one(1), E27.two(a: 1, b: "b"), E27.four((1, 2)), E27.fn({}), E27.last] }
func typesEnumPayload() -> [Any.Type] { [E27.self] }
