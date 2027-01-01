func joinPaths(_ base: [String], _ extra: [String], _ tail: String?) -> String {
    return (base + extra + [tail]).compactMap { $0 }.joined(separator: ":")
}

func appendOptional(_ left: [String], _ right: [String?]) -> [String?] {
    return left + right
}

func prependOptional(_ left: [String?], _ right: [String]) -> [String?] {
    return left + right
}
