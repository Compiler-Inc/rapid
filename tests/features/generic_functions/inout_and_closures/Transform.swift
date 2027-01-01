func exchange<T>(_ a: inout T, _ b: inout T) {
    let held = a
    a = b
    b = held
}

func update<T, R>(_ value: inout T, _ body: (inout T) -> R) -> R {
    return body(&value)
}

func converted<In, Out>(_ values: [In], _ body: (In) throws -> Out) rethrows -> [Out] {
    var result: [Out] = []
    for value in values {
        result.append(try body(value))
    }
    return result
}

func chained<A, B, C>(_ first: @escaping (A) -> B, _ second: @escaping (B) -> C) -> (A) -> C {
    return { second(first($0)) }
}
