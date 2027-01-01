func found(_ yes: Bool) -> (some Collection<Int>)? {
    yes ? [1, 2, 3] : nil
}

func early(_ n: Int) -> (some CustomStringConvertible)? {
    guard n > 0 else { return "zero" }
    return "n" + String(n)
}

func pair() -> (some Hashable, some Equatable) {
    ("left", 4.5)
}

func row(_ n: Int) -> [some Hashable] {
    [n, n + 1, n * n]
}

func table() -> [String: some Comparable] {
    ["a": 3, "b": 1]
}
