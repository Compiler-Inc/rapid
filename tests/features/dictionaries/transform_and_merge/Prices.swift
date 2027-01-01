struct Slot: Hashable {
    let aisle: Int8
    let shelf: Int
}

struct Item: Equatable {
    var name: String
    var price: Double
}

func raised(_ prices: [String: Double], by amount: Double) -> [String: Double] {
    return prices.mapValues { $0 + amount }
}

func combined(_ a: [String: Double], _ b: [String: Double]) -> [String: Double] {
    return a.merging(b) { old, new in old > new ? old : new }
}

func layout(_ names: [String]) -> [Slot: Item] {
    var out: [Slot: Item] = [:]
    for (index, name) in names.enumerated() {
        let slot = Slot(aisle: Int8(index % 2), shelf: index / 2 * 10)
        out[slot] = Item(name: name, price: Double(index) + 0.5)
    }
    return out
}
