func text(_ prices: [String: Double]) -> String {
    return prices.sorted { $0.key < $1.key }
        .map { "\($0.key) \($0.value)" }
        .joined(separator: "; ")
}

func discount(_ items: inout [Slot: Item], aisle: Int8) {
    for slot in items.keys where slot.aisle == aisle {
        items[slot]?.price *= 0.5
        items[slot]?.name += "*"
    }
    items[Slot(aisle: 0, shelf: 10)] = nil
}

func lines(_ items: [Slot: Item]) -> [String] {
    let slots = items.keys.sorted { ($0.aisle, $0.shelf) < ($1.aisle, $1.shelf) }
    return slots.map { slot in
        let item = items[slot]!
        return "\(slot.aisle)/\(slot.shelf) \(item.name) \(item.price)"
    }
}

func expensive(_ prices: [String: Double]) -> [String: Double] {
    return prices.filter { $0.value > 3 }
}
