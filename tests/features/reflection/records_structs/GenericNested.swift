struct N47 { struct I<T> { enum K { case a }; final class C { var t: T? = nil }; var k = K.a } }
extension N47.I where T == Int { struct X { var a = 1 } }; extension Array { struct Ext { var e: Element? = nil } }
func valuesGenericNested() -> [Any] { [N47.I<Int>(), N47.I<Int>.X(), [Int].Ext(), N47.I<String>.C()] }
func typesGenericNested() -> [Any.Type] { [N47.I<Int>.self, N47.I<String>.K.self, N47.I<N47>.C.self, N47.I<Int>.X.self, [Int].Ext.self] }
