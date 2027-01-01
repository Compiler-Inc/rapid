enum Kind: String, CaseIterable, Codable {
    case small, large
}

struct Place: Hashable, Codable {
    var name: String
    var kind: Kind
}
