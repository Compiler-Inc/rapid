struct Counter {
    var value: Int
    var step: Int8
    var changes = 0

    mutating func advance() {
        value += Int(step)
        changes += 1
    }

    mutating func advance(times: Int) -> Int {
        for _ in 0..<times {
            advance()
        }
        return value
    }

    mutating func reverse() {
        step = -step
    }

    mutating func reset(to start: Int) {
        self = Counter(value: start, step: 3)
    }

    func advanced() -> Counter {
        var copy = self
        copy.advance()
        return copy
    }
}
