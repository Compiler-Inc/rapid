func visit<T>(_ f: (Int) throws -> T, _ done: (T) -> Void) { print(T.self) }
func finish() throws -> Never { fatalError() }
visit({ n in
    print(n)
    try finish()
}, { _ in })
visit({ n in
    print(n)
    fatalError()
}, { _ in })
