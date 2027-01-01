func == <T>(lhs: T, rhs: T) -> Bool { true }

struct Plain: Equatable {
    var x: Int
}

struct Hashed: Hashable {
    var x: Int
}

struct Custom: Equatable {
    var x: Int
    static func == (lhs: Custom, rhs: Custom) -> Bool { lhs.x == rhs.x }
}

enum Bare {
    case a, b
}

func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
