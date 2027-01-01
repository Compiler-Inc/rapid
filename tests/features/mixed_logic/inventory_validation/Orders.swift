struct OrderLine {
    let item: String
    let quantity: Int
}

func fulfil(_ order: [OrderLine], from inventory: inout Inventory) throws -> Double {
    var draft = inventory
    var total = 0.0
    for line in order {
        total += try draft.ship(line.item, line.quantity)
    }
    inventory = draft
    return total
}

func process(_ order: [OrderLine], _ inventory: inout Inventory) -> String {
    do {
        let total = try fulfil(order, from: &inventory)
        return "total \(total)"
    } catch InventoryError.unknownItem(let name) {
        return "no such item: \(name)"
    } catch let InventoryError.notEnough(item, wanted, available) {
        return "\(item): wanted \(wanted), short by \(wanted - available)"
    } catch {
        return "rejected: \(error)"
    }
}

func overview(_ inventory: Inventory) -> [String] {
    return inventory.entries.sorted { $0.key < $1.key }.map { name, entry in
        let shelf = entry.shelf.map { "shelf \($0)" } ?? "no shelf"
        return "\(name) \(entry.count) at \(entry.unitPrice), \(shelf)"
    }
}
