class Ba6<T: Equatable> { var v: T; init(_ v: T) { self.v = v } }; struct H6<T: Ba6<Int>> { var t: T }; final class D6: Ba6<Int> { var q = 1 }
func valuesGenericSuper() -> [Any] { [H6(t: D6(3))] }
func typesGenericSuper() -> [Any.Type] { [H6<D6>.self, H6<Ba6<Int>>.self] }
