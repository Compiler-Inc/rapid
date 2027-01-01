func values() -> [String] {
    let notes: [String?] = ["a", nil, "c"]
    let pairs = [(1, "x"), (2, "y")]
    let named = [(width: 1, height: 2.5)]
    return ["\(notes.compactMap(\.self)) \([[1, 2], [3]].flatMap(\.self))",
            "a1 b".filter(\.isLetter), "\("a1b".contains(where: \.isNumber))",
            "\(pairs.map(\.0)) \(pairs.map(\.1)) \(named.map(\.height))",
            "\(Array(["p", "q"].enumerated()).map(\.offset)) \(["k": 2].map(\.value))"]
}
