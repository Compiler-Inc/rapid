func either(_ value: Int?, _ other: @autoclosure () throws -> Int) rethrows -> Int {
    if let value { return value }
    return try other()
}

func autoclosure() -> String {
    do {
        return "value \(try either(nil, fail("autoclosure")))"
    } catch {
        return "caught \((error as? Failure)?.name ?? "something else")"
    }
}
