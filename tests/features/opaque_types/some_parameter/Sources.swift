protocol Source {
    var title: String { get }
    mutating func next() -> Int?
}

struct Countdown: Source {
    let title: String
    var remaining: Int

    mutating func next() -> Int? {
        if remaining == 0 {
            return nil
        }
        remaining -= 1
        return remaining * 3
    }
}

struct Fixed: Source {
    var urgent: Bool
    var values: [Int]
    var title: String { return urgent ? "urgent list" : "list" }

    mutating func next() -> Int? {
        return values.isEmpty ? nil : values.removeFirst()
    }
}
