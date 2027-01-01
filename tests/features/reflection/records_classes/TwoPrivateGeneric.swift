fileprivate struct A19<T> { fileprivate struct B { var t: T }; var b: B }; private enum G19<T> { case x(T), y }
func valuesTwoPrivateGeneric() -> [Any] { [A19(b: A19<Int>.B(t: 1)), G19.x("s"), G19<Int>.y] }
func typesTwoPrivateGeneric() -> [Any.Type] { [A19<Int>.self, A19<String>.B.self] }
