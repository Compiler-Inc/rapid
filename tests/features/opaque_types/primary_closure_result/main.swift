func entries<V>(_ value: V) -> some Sequence<V?> {
    return sequence(state: 0) { i in
        guard i < 2 else { return .none }
        i += 1
        if i == 1 { return value }
        return .some(nil)
    }
}
print(Array(entries(42)).map { $0 ?? 0 })
