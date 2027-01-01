func fares() -> [Double] {
    return [
        fare(from: 10, to: 110),
        fare(from: 10, to: 110, discount: 0.5),
        fare(from: 10, to: 110, bags: -1),
        fare(from: 110, to: 10, discount: 0, bags: 5),
    ]
}

func tickets(for name: String) -> [String] {
    return [
        ticket(name),
        ticket(name, true),
        ticket(name, note: "window please"),
        ticket(name, seat: "4F", note: "", true),
    ]
}

func numbers() -> [Int] {
    return [nextNumber(after: 1), nextNumber(after: 1, -9), nextNumber(after: 300)]
}
