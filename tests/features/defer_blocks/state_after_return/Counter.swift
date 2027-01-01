struct Counter {
    var value: Int
    var history: [Int] = []

    mutating func next() -> Int {
        defer { value += 5 }
        return value
    }

    mutating func reset() -> String {
        defer {
            history.append(value)
            value = -1
        }
        return "was \(value) after \(history.count) resets"
    }
}

final class Door {
    var isOpen = false
    var visits: Int16 = 0

    func enter(_ action: (Door) -> String) -> String {
        isOpen = true
        defer {
            isOpen = false
            visits += 1
        }
        return action(self)
    }
}
