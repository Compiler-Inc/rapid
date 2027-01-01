struct T89<A> { var t: (A, b: Int); var f: ((A) -> A)?; var d: [Int: (A, A)] }
func valuesTwoTupleGeneric() -> [Any] { [T89(t: (1, b: 2), f: nil, d: [1: (2, 3)])] }
func typesTwoTupleGeneric() -> [Any.Type] { [T89<Int>.self, T89<String>.self] }
