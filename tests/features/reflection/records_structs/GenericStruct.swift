struct Box51<T> { var t: T; var us: [T]; var o: T?; var i = 1 }; struct Two51<A, B> { var a: A; var b: B }
func valuesGenericStruct() -> [Any] { [Box51(t: 1, us: [2], o: nil), Box51(t: "a", us: [], o: "b"), Two51(a: true, b: Two51(a: 1.5, b: "x"))] }
func typesGenericStruct() -> [Any.Type] { [Box51<Int>.self, Box51<Box51<String>>.self, Two51<Int8, Int>.self, Two51<Int, Int8>.self] }
