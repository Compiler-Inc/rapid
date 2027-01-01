enum Shelf: Int {
    case low = 1, middle, high

    init?(rawValue: Int) {
        switch rawValue {
        case 1...3: self = .low
        case 4: self = .middle
        default: return nil
        }
    }
}

enum Coin: String {
    case copper, silver

    var rawValue: String {
        if self == .copper { "Cu" } else { "Ag" }
    }
}

enum Gate: UInt8 {
    case open = 7, shut
}

enum Lane: String {
    case left, right
}

extension Lane {
    init?(rawValue: String) {
        if rawValue.isEmpty { return nil } else { self = rawValue.count > 4 ? .right : .left }
    }
}
