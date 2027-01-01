enum InventoryError: Error {
    case unknownItem(String)
    case notEnough(item: String, wanted: Int, available: Int)
    case invalidQuantity(Int)
}

struct Entry {
    var count: Int
    var unitPrice: Double
    var shelf: Int8?
}

struct Inventory {
    private(set) var entries: [String: Entry] = [:]
    private(set) var history: [String] = []

    mutating func receive(_ name: String, _ count: Int, price: Double, shelf: Int8? = nil) throws {
        guard count > 0 else { throw InventoryError.invalidQuantity(count) }
        if var entry = entries[name] {
            entry.count += count
            entry.unitPrice = price
            entry.shelf = shelf ?? entry.shelf
            entries[name] = entry
        } else {
            entries[name] = Entry(count: count, unitPrice: price, shelf: shelf)
        }
        history.append("+\(count) \(name)")
    }

    mutating func ship(_ name: String, _ count: Int) throws -> Double {
        guard count > 0 else { throw InventoryError.invalidQuantity(count) }
        guard let entry = entries[name] else { throw InventoryError.unknownItem(name) }
        guard entry.count >= count else {
            throw InventoryError.notEnough(item: name, wanted: count, available: entry.count)
        }
        entries[name]?.count -= count
        history.append("-\(count) \(name)")
        return Double(count) * entry.unitPrice
    }
}
