struct MapTable<Key: Hashable, Value> {
    var items: [(key: Key, value: Value)] = []
    subscript(key: Key) -> Value? {
        for pair in items where pair.key == key { return pair.value }
        return nil
    }
}
extension MapTable: RandomAccessCollection {
    var startIndex: Int { 0 }
    var endIndex: Int { items.count }
    subscript(position: Int) -> (key: Key, value: Value) {
        items[position]
    }
}
extension MapTable: Equatable where Value: Equatable {
    static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.items.count == rhs.items.count
    }
}
func firstKey<K: Hashable, V>(_ table: MapTable<K, V>) -> K? {
    for elem in table {
        return elem.key
    }
    return nil
}
var t = MapTable<String, Int>()
t.items.append((key: "a", value: 1))
print(firstKey(t) == "a" ? "ok" : "bad")
