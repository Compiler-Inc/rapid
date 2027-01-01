enum Lookup {
    case found(Int)
    case missing
    case blocked
}

enum Title {
    case none
    case text(String)
}

func lookup(_ key: Int, in values: [Int]) -> Lookup {
    if key < 0 {
        return .blocked
    }
    if key >= values.count {
        return .missing
    }
    return .found(values[key])
}
