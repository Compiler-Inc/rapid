/// Inside of a member whose where clause says what `Value` is, `self` has that type too.
struct Lists<Value> {
    var items: [Value]

    mutating func addAll<S: Sequence>(_ more: S) where Value == [S.Element] {
        for element in more { items[0].append(element) }
    }

    mutating func addLast<T>(_ element: T) where Value == [T] {
        items[items.count - 1].append(element)
        let count = items[0].count
        if count > 0 { items[0][count - 1] = element }
    }

    init(items: [Value]) { self.items = items }

    init<T>(one element: T) where Value == [T] {
        self.items = [[element]]
        addLast(element)
    }

    subscript<T>(at index: Int, _ kind: T.Type) -> T? where Value == [T] {
        get {
            guard items[0].indices.contains(index) else { return nil }
            return items[0][index]
        }
        set { if let newValue { items[0][index] = newValue } }
    }
}
