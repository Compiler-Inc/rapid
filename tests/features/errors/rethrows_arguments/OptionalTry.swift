func otherwise(_ value: Int?, _ other: @autoclosure () throws -> Int) rethrows -> Int {
    if let value { return value }
    return try other()
}

func optionalTry() -> [Int?] {
    let missing = try? otherwise(nil, fail("optional try"))
    let there = try? otherwise(4, fail("optional try"))
    let inside: () -> Int = { otherwise(nil, (try? fail("inside")) ?? 6) }
    return [missing, there, otherwise(nil, 5), inside()]
}
