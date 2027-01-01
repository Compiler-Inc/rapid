// Parameters that `some` adds have no name.
func check<Value: Hashable>(_ value: Value, _ change: (Value) -> some Hashable) -> Bool {
    change(value) == change(value)
}

func firsts(_ items: some Collection<some Equatable>) -> Bool { items.first == items.first }

func sum(_ numbers: some Sequence<Int>, _ texts: some Sequence<String>) -> Int {
    numbers.reduce(0, +) + texts.reduce(0) { $0 + $1.count }
}

func described(_ item: (some Hashable)?, _ rest: [some CustomStringConvertible]) -> String {
    "\(item == nil) \(rest.map(\.description))"
}

func uses() -> [String] {
    [
        "\(check(3) { $0 + 1 }) \(check("a") { [$0] })",
        "\(firsts([1, 2])) \(firsts("ab"))",
        "\(sum(1...3, ["a", "bc"]))",
        described(4, [1.5, 2]), described(nil as Int?, ["x"]),
    ]
}
