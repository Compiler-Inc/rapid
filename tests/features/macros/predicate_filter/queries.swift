import Foundation

func inStock(below limit: Double) -> Predicate<Item> {
    #Predicate { $0.stock > 0 && $0.price < limit }
}

let named = #Predicate<Item> { item in
    item.name.contains("a") || item.note != nil
}

func tagged(_ tag: String) -> Predicate<Item> {
    #Predicate<Item> { item in item.tags.contains(tag) && !item.name.isEmpty }
}

func pair(_ least: Int) -> Predicate<Item, Int> {
    #Predicate<Item, Int> { item, wanted in item.stock >= wanted && wanted > least }
}

func names(_ p: Predicate<Item>) throws -> [String] {
    try shelf.filter(p).map(\.name)
}
