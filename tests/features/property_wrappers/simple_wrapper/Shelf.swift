struct Shelf {
    var open: Bool
    @NonNegative var count: Int
    var price: Double

    init(open: Bool, price: Double) {
        self.open = open
        self.price = price
    }

    var worth: Double { Double(count) * price }

    var refusals: Int8 { _count.rejected }

    mutating func remove(_ n: Int) {
        count -= n
    }
}

func describe(_ shelf: Shelf) -> String {
    return "\(shelf.open) \(shelf.count) \(shelf.price) \(shelf.worth) \(shelf.refusals)"
}
