import Foundation

func inventoryText(_ inventory: Inventory) throws -> String {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    return String(decoding: try encoder.encode(inventory), as: UTF8.self)
}

func inventory(from text: String) throws -> Inventory {
    return try JSONDecoder().decode(Inventory.self, from: Data(text.utf8))
}

func items(from text: String) throws -> [Item] {
    return try JSONDecoder().decode([Item].self, from: Data(text.utf8))
}

func restocked(_ inventory: Inventory, with extra: [Item]) -> Inventory {
    var result = inventory
    for item in extra {
        result.items.append(item)
        result.featured[item.code] = item
        result.limits[item.code, default: 100] += Int(item.count)
    }
    return result
}
