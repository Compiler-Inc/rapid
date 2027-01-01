enum R32<A, B> { case l(A), r(B), n }; enum G32<T> { case some(T), empty }
func valuesGenericEnum() -> [Any] { [R32<Int, String>.l(1), R32<Int, String>.r("x"), R32<Int, String>.n, G32.some(2.5), G32<Bool>.empty] }
func typesGenericEnum() -> [Any.Type] { [R32<Int, String>.self, R32<Bool, Bool>.self, G32<Int>.self, G32<Bool>.self, R32<UInt8, G32<UInt8>>.self] }
