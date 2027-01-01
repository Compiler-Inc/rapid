func outranks(_ left: Priority, _ right: Priority) -> Bool {
    return left.rawValue > right.rawValue
}

func grade(for raw: UInt8) -> String {
    guard let grade = Grade(rawValue: raw) else {
        return "no grade \(raw)"
    }
    switch grade {
    case .a: return "A \(grade.rawValue)"
    case .b: return "B \(grade.rawValue)"
    case .c: return "C \(grade.rawValue)"
    case .f: return "F \(grade.rawValue)"
    }
}
