extension Sequence {
    func sorted<K: Comparable>(by key: KeyPath<Element, K>) -> [Element] {
        sorted { $0[keyPath: key] < $1[keyPath: key] }
    }
}
func pairs(_ lookup: [String: Int]) -> [(String, Int)] {
    lookup.map { $0 }.sorted(by: \.key)
}
print(pairs(["a": 1, "b": 3])[0].0)
