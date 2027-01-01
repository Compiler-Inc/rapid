extension Array {
    func sorted<Key: Comparable>(by path: KeyPath<Element, Key>, descending: Bool = false) -> [Element] {
        return sorted { a, b in
            let left = a[keyPath: path]
            let right = b[keyPath: path]
            return descending ? left > right : left < right
        }
    }

    func total(_ path: KeyPath<Element, Int>) -> Int {
        return reduce(0) { $0 + $1[keyPath: path] }
    }
}
