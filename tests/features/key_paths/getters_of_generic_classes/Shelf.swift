// What a key path to a property of a class is known by lies behind the requirements of the class. Those of marker protocols are not there.
class Shelf<Item: Sendable> {
    var items: [Item]
    init(_ items: [Item]) { self.items = items }
    var count: Int { items.count }
    var first: Item? { items.first }
}

class Pair<Key: Hashable & Sendable, Value: Sendable & Equatable> where Value: CustomStringConvertible {
    var known: [Key: Value] = [:]
    var before: Int { 1 }
    var size: Int { known.count }
    subscript(key: Key) -> String { known[key]?.description ?? "none" }
}

class Low: Pair<String, Int> {
    override var size: Int { -super.size }
}

func countPath() -> KeyPath<Shelf<Int>, Int> { \.count }
func firstPath<T: Sendable>(_: T.Type) -> KeyPath<Shelf<T>, T?> { \.first }
func sizePath() -> KeyPath<Pair<String, Int>, Int> { \.size }
func keyPath(_ key: String) -> KeyPath<Pair<String, Int>, String> { \.[key] }
