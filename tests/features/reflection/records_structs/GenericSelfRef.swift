struct Tree50<T> { var v: T; var kids: [Tree50<T>] }; indirect enum L50<T> { case nilL, cons(T, L50<T>) }
func valuesGenericSelfRef() -> [Any] { [Tree50(v: 1, kids: [Tree50(v: 2, kids: [])]), L50<Int>.cons(1, .cons(2, .nilL))] }
func typesGenericSelfRef() -> [Any.Type] { [Tree50<Int>.self, L50<String>.self] }
