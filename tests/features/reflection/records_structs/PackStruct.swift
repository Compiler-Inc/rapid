struct Pk54<each T> { var t: (repeat each T) }
func valuesPackStruct() -> [Any] { [Pk54(t: (1, "a"))] }
func typesPackStruct() -> [Any.Type] { [Pk54<Int, String>.self, Pk54<Bool>.self, Pk54< >.self] }
