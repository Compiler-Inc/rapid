struct Entry<Key: Comparable, Value> {
    let key: Key
    var value: Value
    var hits: Int8 = 0
}

struct SortedTable<Key: Comparable, Value> {
    private(set) var entries: [Entry<Key, Value>] = []

    init() {}

    mutating func set(_ key: Key, _ value: Value) {
        var index = 0
        while index < entries.count && entries[index].key < key {
            index += 1
        }
        if index < entries.count && entries[index].key == key {
            entries[index].value = value
            entries[index].hits += 1
        } else {
            entries.insert(Entry(key: key, value: value), at: index)
        }
    }

    subscript(key: Key) -> Value? {
        for entry in entries where entry.key == key {
            return entry.value
        }
        return nil
    }
}
