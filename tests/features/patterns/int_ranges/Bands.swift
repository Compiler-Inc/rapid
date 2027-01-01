func band(_ age: Int) -> String {
    switch age {
    case ..<0:
        return "unborn"
    case 0:
        return "newborn"
    case 1...12:
        return "child"
    case 13..<20:
        return "teen"
    case 20, 30, 40, 50:
        return "round"
    case 21...:
        return "adult"
    default:
        return "unreachable"
    }
}

func suffix(_ n: Int) -> String {
    switch n % 100 {
    case 11, 12, 13:
        return "th"
    default:
        switch n % 10 {
        case 1: return "st"
        case 2: return "nd"
        case 3: return "rd"
        default: return "th"
        }
    }
}
