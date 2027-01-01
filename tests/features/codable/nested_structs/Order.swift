struct Address: Codable, Equatable {
    var street: String
    var number: Int16
    var geo: Point

    struct Point: Codable, Equatable {
        var x: Double
        var y: Double
    }
}

struct Order: Codable, Equatable {
    let id: Int
    var urgent: Bool
    var ship: Address
    var bill: Address?
}
