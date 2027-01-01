struct Item: Codable, Equatable {
    var code: String
    var count: Int16
    var weight: Double
}

struct Inventory: Codable, Equatable {
    var items: [Item] = []
    var limits: [String: Int] = [:]
    var shelves: [Int: [String]] = [:]
    var featured: [String: Item] = [:]
    var flags: [Bool] = []
}

extension Inventory {
    var totalWeight: Double {
        return items.reduce(0) { $0 + Double($1.count) * $1.weight }
    }

    var sortedLimitNames: [String] { limits.keys.sorted() }
}
