struct Corner: Equatable {
    var round: Bool
    var size: Double
}

struct Shape: Equatable {
    var sides: Int
    var corner: Corner
}
