func run(_ make: (() throws -> Int)?) rethrows -> Int {
    return try make?() ?? 0
}

func optionalFunction() -> String {
    do {
        return "value \(try run { throw Failure(name: "optional function") })"
    } catch {
        return "caught \((error as? Failure)?.name ?? "something else")"
    }
}

func optionalFunctionWithout() -> [Int] {
    return [run(nil), run { 3 }]
}
