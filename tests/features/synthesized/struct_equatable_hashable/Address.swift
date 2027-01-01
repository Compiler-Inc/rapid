struct Address: Equatable, Hashable {
    var number: Int8
    var street: String
    var latitude: Double
    var gate: Int?
    var listed: Bool
}

struct Household: Hashable {
    var address: Address
    var members: [String]
}
