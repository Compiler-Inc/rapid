func both(first: (() -> Int)? = nil, second: (() -> Int)? = nil) -> String {
    "\(first.map { $0() } ?? -1) \(second.map { $0() } ?? -1)"
}

func needed(first: () -> Int = { 0 }, count: Int = 5, second: () -> Int) -> String {
    "\(first()) \(count) \(second())"
}

func mixed(_ start: Int, transform: ((Int) -> Int)? = nil, done: (() -> Int)? = nil) -> String {
    "\(transform?(start) ?? -1) \(done?() ?? -1)"
}

func calls() -> [String] {
    [needed { 7 }, mixed(3) { $0 + 1 }, both(first: { 1 }) { 2 }, both { 3 } second: { 4 }]
}
