enum Season: CaseIterable {
    case spring, summer, autumn, winter

    var warmth: Int {
        switch self {
        case .spring: return 14
        case .summer: return 27
        case .autumn: return 9
        case .winter: return -6
        }
    }
}

enum Suit: String, CaseIterable {
    case leaves
    case bells = "round bells"
    case acorns
}

enum Gate: Int8, CaseIterable {
    case left = -4
    case middle = 20
    case right
}
