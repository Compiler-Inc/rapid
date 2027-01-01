func kind<T: Counted<String>>(_ value: T) -> String { return "counted" }
func kind<T>(_ value: T) -> String { return "anything" }

func order<T: Turned<Int, String>>(_ value: T) -> String { return "turned" }
func order<T>(_ value: T) -> String { return "anything" }

func holds<T: IntHolder>(_ value: T) -> String { return "an integer" }
func holds<T: Holder>(_ value: T) -> String { return "something" }

func longer<V, T: CountedLists<V>>(_ value: T, by extra: V) -> [V] {
    return value.second + [extra]
}

func describe(_ value: some LabelledPair<Int, String>) -> String {
    return "\(value.first + 1) \(value.second) \(value.label)"
}

// This Item is a parameter, that of the alias is the struct.
func weigh<Item, T: ItemHolder>(_ other: Item, _ value: T) -> String {
    return "\(other) \(value.item.weight)"
}

func matches<T, U>(_ value: T, _ wanted: U) -> Bool where T: Counted<U>, U: Equatable {
    return value.second == wanted
}

func enter<R: Room>(_ room: R) -> Int {
    return room.inside.item + 1
}

extension Array where Element: IntHolder {
    var total: Int { return reduce(0) { $0 + $1.item } }
}
