enum Slot: Hashable {
    case taken(Int)
    case free
}

enum Word: Hashable {
    case text(String)
    case missing
}
