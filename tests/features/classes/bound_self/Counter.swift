protocol Constructible {
    static func withLevel(_ n: Int) -> Self
}

class Counter: Constructible {
    let level: Int
    required init(_ n: Int) { level = n }

    class func withLevel(_ n: Int) -> Self { self.init(n) }
    class func positive(_ n: Int) -> Self? { n > 0 ? self.init(n) : nil }
    func advanced() -> Self { type(of: self).init(level + 1) }
}

final class Scaled: Counter {
    var doubled: Int { level * 2 }
}

struct Factory<T: Counter> {
    func build(_ n: Int) -> T { T.withLevel(n) }
    func maybe(_ n: Int) -> T? { T.positive(n) }
}

func step<T: Counter>(_ counter: T) -> T { counter.advanced() }
func start<T: Counter>(_ type: T.Type) -> T { type.withLevel(4) }
