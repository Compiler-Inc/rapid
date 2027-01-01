private func formatOptionalMap(expected: [String: [String?]]) -> String {
    expected.keys.sorted().map { key in
        let vals = expected[key]!.map { $0 ?? "-" }.joined(separator: ",")
        return "\(key):\(vals)"
    }.joined(separator: ";")
}

private func formatPairs(_ pairs: [(String, Int)]) -> String {
    pairs.map { "\($0.0)=\($0.1)" }.joined(separator: ",")
}

func runCovariantAndLiteralMap() -> String {
    let raw: [String: [String]] = ["b": ["y"], "a": ["x", "z"]]
    let first = formatOptionalMap(expected: raw.mapValues { list in
        list.map { "\($0)!" }
    })
    let second = formatPairs(["p", "q"].enumerated().map { (key: $0.element, value: $0.offset) })
    let third = formatPairs(["m", "n"].map { (key: $0, value: 0) })
    return "\(first) | \(second) | \(third)"
}
