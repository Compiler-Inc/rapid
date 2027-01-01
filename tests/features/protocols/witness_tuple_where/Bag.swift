public protocol MapLike {
    associatedtype Key
    associatedtype Value

    init<S: Sequence>(
        _ pairs: S,
        uniquingKeysWith combine: (Value, Value) throws -> Value
    ) rethrows where S.Element == (Key, Value)

    mutating func merge<S: Sequence>(
        _ pairs: __owned S,
        uniquingKeysWith combine: (Value, Value) throws -> Value
    ) rethrows where S.Element == (Key, Value)

    __consuming func merging<S: Sequence>(
        _ other: __owned S,
        uniquingKeysWith combine: (Value, Value) throws -> Value
    ) rethrows -> Self where S.Element == (Key, Value)
}

public struct Bag<Key: Hashable, Value>: MapLike {
    public var items: [Key: Value] = [:]

    public init<S: Sequence>(
        _ pairs: S,
        uniquingKeysWith combine: (Value, Value) throws -> Value
    ) rethrows where S.Element == (Key, Value) {
        items = try Dictionary(pairs, uniquingKeysWith: combine)
    }

    public mutating func merge<S: Sequence>(
        _ pairs: __owned S,
        uniquingKeysWith combine: (Value, Value) throws -> Value
    ) rethrows where S.Element == (Key, Value) {
        try items.merge(pairs, uniquingKeysWith: combine)
    }

    public __consuming func merging<S: Sequence>(
        _ other: __owned S,
        uniquingKeysWith combine: (Value, Value) throws -> Value
    ) rethrows -> Self where S.Element == (Key, Value) {
        var copy = self
        try copy.merge(other, uniquingKeysWith: combine)
        return copy
    }
}

func useMapLike<M: MapLike>(_ pairs: [(M.Key, M.Value)], _ extra: [(M.Key, M.Value)], _ combine: (M.Value, M.Value) -> M.Value) -> M {
    var m = M(pairs, uniquingKeysWith: combine)
    m.merge(extra, uniquingKeysWith: combine)
    return m.merging(extra, uniquingKeysWith: combine)
}

func checkBag() -> String {
    let b: Bag<String, Int> = useMapLike([("a", 1), ("a", 2)], [("b", 3), ("a", 4)], +)
    return "\(b.items["a"] ?? -1) \(b.items["b"] ?? -1)"
}
