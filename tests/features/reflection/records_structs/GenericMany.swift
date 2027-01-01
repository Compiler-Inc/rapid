struct Q46<A, B, C, D, E> { var a: A; var b: B; var c: C; var d: D; var e: E }
func valuesGenericMany() -> [Any] { [Q46(a: 1, b: "b", c: 2.5, d: true, e: UInt8(3))] }
func typesGenericMany() -> [Any.Type] { [Q46<Int, Int8, Int, Int8, Int>.self] }
