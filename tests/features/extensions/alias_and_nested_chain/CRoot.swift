struct Root {}

extension Root {
    struct Mid {}
}

struct Box<T> {
    var item: T
}

protocol Metered {
    var amount: Int { get }
}

struct Gauge: Metered {
    var amount: Int
}
