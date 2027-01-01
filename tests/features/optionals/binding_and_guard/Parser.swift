func digit(_ text: String) -> Int? {
    switch text {
    case "one": return 1
    case "two": return 2
    case "minus nine": return -9
    default: return nil
    }
}

func half(_ number: Int) -> Double? {
    if number < 0 {
        return nil
    }
    return Double(number) / 2
}

func shortName(_ text: String) -> String? {
    guard text.count <= 5 else { return nil }
    return text
}
