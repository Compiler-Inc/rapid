/// A sequence that brings its own `map` and `contains` and takes everything else from the protocol's extensions.
struct Countdown: Sequence, IteratorProtocol {
    var current: Int
    mutating func next() -> Int? {
        if current == 0 { return nil }
        defer { current -= 1 }
        return current
    }
    func map(_ change: (Int) -> Int) -> [Int] { [change(current)] }
    func contains(_ value: Int) -> String { value <= current ? "inside" : "outside" }
}

/// Only the requirements of the protocol are known here, so the library's `map` is the one that is called.
func generic<S: Sequence>(_ items: S) -> [String] where S.Element == Int {
    items.map { "\($0)" } + ["\(items.contains(2))"]
}

func count(from start: Int) -> [String] {
    let down = Countdown(current: start)
    return [
        "\(down.map { $0 * 3 })", down.contains(9), "\(generic(down))",
        "\(down.sorted()) \(down.reduce(0, +)) \(down.min() ?? -1) \(down.filter { $0 % 2 == 1 })",
    ]
}
