func sumLabeled<S: Sequence>(_ items: S) -> Int where S.Element == (key: String, value: Int) {
    var total = 0
    for item in items { total += item.value }
    return total
}

func sumPartial<S: Sequence>(_ items: S) -> Int where S.Element == (a: Int, b: String) {
    var total = 0
    for item in items { total += item.a }
    return total
}

func sumOptional<S: Sequence>(_ items: S) -> Int where S.Element == (a: Int, b: String)? {
    var total = 0
    for item in items {
        if let item { total += item.a }
    }
    return total
}

func countNested<S: Sequence>(_ items: S) -> Int where S.Element == ((Int, String), Bool) {
    var total = 0
    for item in items {
        if item.1 { total += item.0.0 }
    }
    return total
}

func runCases() -> String {
    let labeled: [(key: String, value: Int)] = [("a", 2), ("b", 5)]
    let dict = Dictionary(uniqueKeysWithValues: labeled)
    let unlabeled: [(String, Int)] = [("x", 3), ("y", 4)]
    let partial: [(a: Int, String)] = [(10, "p"), (20, "q")]
    let opt: [(Int, String)?] = [(6, "o"), nil, (1, "z")]
    let nested: [((a: Int, b: String), Bool)] = [((8, "n"), true), ((99, "m"), false)]
    return "\((dict["a"] ?? 0) + (dict["b"] ?? 0)),\(sumLabeled(unlabeled)),\(sumPartial(partial)),\(sumOptional(opt)),\(countNested(nested))"
}
