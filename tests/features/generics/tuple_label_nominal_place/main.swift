struct SortedPairs<Key: Comparable, Value> {
    typealias Element = (key: Key, value: Value)
    let items: [Element]

    init<S: Sequence>(uniqueKeysWithValues elements: S) where S.Element == Element {
        self.items = elements.map { (key: $0.key, value: $0.value) }.sorted { $0.key < $1.key }
    }
}

let p = SortedPairs(uniqueKeysWithValues: (0..<4).map { ($0, $0 * 2) })
print(p.items.map { "\($0.key):\($0.value)" }.joined(separator: ","))
