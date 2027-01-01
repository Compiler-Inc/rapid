struct S61<T> { var c: C61<T>; var a: [S61<T>]; var o: Opt61<T> }; final class C61<T> { var s: S61<T>? = nil }; enum Opt61<T> { case a(C61<T>), b([S61<T>]), n }
func valuesTwoCycleStruct() -> [Any] { [S61(c: C61<Int>(), a: [], o: .n)] }
func typesTwoCycleStruct() -> [Any.Type] { [S61<Int>.self, C61<S61<String>>.self, Opt61<Int>.self] }
