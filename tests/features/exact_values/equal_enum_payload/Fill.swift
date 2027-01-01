enum Fill: Equatable {
    case level(Int)
    case empty
    case full
}

enum Note: Equatable {
    case text(String)
    case none
    case hidden
    case lost
}
