func whenGiven<T>(_ f: ((Row) -> T)?) -> T? { f?(Row(count: 8)) }
func concurrent(_ f: @escaping @Sendable (Row) -> Int) -> Int { f(Row(count: 6)) }
func typed<T, E: Error>(_ f: (Row) throws(E) -> T) throws(E) -> T { try f(Row(count: 9)) }

func converted() -> [String] {
    let maybe: ((Row) -> Int)? = \.count
    let throwing: (Row) throws -> Int? = \.count
    let boxed: (Row) -> Any = \.count
    let wrapped: [Int?] = [Row(count: 2)].map(\.count)
    return ["\(whenGiven(\.count) ?? 0)", "\(concurrent(\.count)) \(typed(\.count))", "\(maybe!(Row(count: 4)))",
            "\((try? throwing(Row(count: 5))) ?? 0)", "\((boxed(Row()) as? Int) ?? 0)", "\(wrapped)"]
}

func throughClasses() -> [String] {
    let sides: (Square) -> Int = \Shape.sides
    let wrapped: (Square) -> Int? = \.sides
    let square = Square()
    square.inner = Shape()
    return ["\(sides(square)) \(wrapped(square) ?? 0)", [square, square].map(\.name).joined(), "\([square, Square()].map(\.inner?.sides))"]
}
