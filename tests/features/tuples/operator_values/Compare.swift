func pairsEqual(_ a: [(String, String)], _ b: [(String, String)]) -> Bool {
    return a.elementsEqual(b, by: ==)
}

func sortedEntries(_ d: [String: Int]) -> [String] {
    return d.sorted(by: <).map { "\($0.key)=\($0.value)" }
}

func triplesEqual(_ a: [(Int, String, Bool)], _ b: [(Int, String, Bool)]) -> Bool {
    return a.elementsEqual(b, by: ==)
}

func labeledLess(_ a: (key: String, value: Int), _ b: (key: String, value: Int)) -> Bool {
    return a < b
}
