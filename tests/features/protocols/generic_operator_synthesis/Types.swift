struct Plain: Equatable {
    var x: Int
}

struct PlainHash: Hashable {
    var x: Int
}

struct Described: Equatable, CustomStringConvertible {
    var x: Int
    var description: String { "same" }
}

struct TaggedHash: Hashable, Tag {
    var x: Int
}

// Ambiguous between Left and Right generic operators -> Swift falls back to synthesized Equatable.
struct BothAmbig: Equatable, Left, Right {
    var x: Int
}

enum PlainOrder: Comparable {
    case a, b
}

enum TaggedOrder: Comparable, OrderTag {
    case a, b
}

func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func lt<T: Comparable>(_ a: T, _ b: T) -> Bool { a < b }
