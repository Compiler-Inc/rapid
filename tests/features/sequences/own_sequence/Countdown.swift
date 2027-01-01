struct Countdown: Sequence, IteratorProtocol {
    var current: Int
    let step: Int

    mutating func next() -> Int? {
        guard current >= 0 else { return nil }
        defer { current -= step }
        return current
    }
}

struct Fibonacci: Sequence {
    let limit: Int

    func makeIterator() -> Iterator {
        return Iterator(limit: limit)
    }

    struct Iterator: IteratorProtocol {
        let limit: Int
        var a = 0
        var b = 1

        mutating func next() -> Int? {
            let value = a
            if value > limit { return nil }
            (a, b) = (b, a + b)
            return value
        }
    }
}
