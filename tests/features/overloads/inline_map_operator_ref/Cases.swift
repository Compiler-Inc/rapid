struct FoldMap<K: Hashable, V> {
    var storage: [K: V] = [:]

    init() {}

    init(_ pairs: some Sequence<(K, V)>, uniquingKeysWith combine: (V, V) throws -> V) rethrows {
        for (k, v) in pairs {
            if let existing = storage[k] {
                storage[k] = try combine(existing, v)
            } else {
                storage[k] = v
            }
        }
    }
}

func runInlineMapOperatorRef() -> String {
    let map = FoldMap(["a", "b", "a"].map { ($0, 1) }, uniquingKeysWith: +)
    return map.storage.keys.sorted().map { "\($0)=\(map.storage[$0]!)" }.joined(separator: ",")
}
