struct Point {
    let x: Int
    var y: Int
    init(x: Int, y: Int) {
        self.x = x
        self.y = y
    }
    init(both: Int) { self.init(x: both, y: both) }
}
struct Plain {
    let a: Int
    var name: String
}
struct Given {
    var count = 7
    var text: String?
    let flag: Bool
}
struct AllGiven {
    var one = 1
    var two = 2
}
struct Maybe {
    let x: Int
    init?(positive: Int) {
        if positive < 0 { return nil }
        x = positive
    }
    init?(other: Int) { self.init(positive: other) }
    init(sure: Int) { self.init(positive: sure)! }
}
struct Pair<A, B> {
    var a: A
    let b: B
    init(first: A, second: B) {
        a = first
        b = second
    }
}
struct Holder<T> {
    let value: T
    var next: Int = 3
}
struct Bad: Error {}
struct Throwing {
    let x: Int
    init(_ v: Int) throws {
        if v == 0 { throw Bad() }
        x = v
    }
    init(twice v: Int) throws { try self.init(v) }
}
enum Direction {
    case left, right
    init(isLeft: Bool) {
        if isLeft { self = .left } else { self = .right }
    }
}
extension Point {
    init() { self.init(both: 0) }
}
