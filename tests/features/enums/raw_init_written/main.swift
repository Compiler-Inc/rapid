func name<T: RawRepresentable>(_ value: T) -> String where T.RawValue: Hashable {
    return "\(value.rawValue) \(T(rawValue: value.rawValue)! == value) \(Set([value.rawValue]).count)"
}

func same<T: Hashable>(_ a: T, _ b: T) -> Bool {
    return a == b && a.hashValue == b.hashValue
}

print(Shelf(rawValue: 2) as Any, Shelf(rawValue: 4)!, Shelf(rawValue: 9) == nil, Shelf.high.rawValue)
print(Gate(rawValue: 8)!, Gate(rawValue: 9) == nil, name(Gate.open), name(Gate.shut))
print(Lane(rawValue: "") == nil, Lane(rawValue: "abc")!, Lane(rawValue: "abcdef")!, Lane.left.rawValue)
print(name(Shelf.low), name(Shelf.middle), name(Lane.right))
print(same(Gate.open, .open), same(Gate.open, .shut), same(Lane.left, .right), same(Shelf.high, .high))
print(Coin.copper.rawValue, Coin.silver.rawValue)
