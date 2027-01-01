enum Priority: Int {
    case low = -5
    case normal = 10
    case high
    case urgent = 500
}

enum Grade: UInt8 {
    case a = 65, b, c
    case f = 250
}

func priority(from number: Int) -> Priority {
    return Priority(rawValue: number) ?? .normal
}
