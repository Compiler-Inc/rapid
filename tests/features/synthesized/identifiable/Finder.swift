func find<Item: Identifiable>(_ id: Item.ID, in items: [Item]) -> Item? {
    for item in items where item.id == id {
        return item
    }
    return nil
}

func ids<Item: Identifiable>(_ items: [Item]) -> [Item.ID] {
    return items.map { $0.id }
}

func rate(_ songs: [Song], id: Int, as rating: Int8) -> [Song] {
    var copy = songs
    if let index = copy.firstIndex(where: { $0.id == id }) {
        copy[index].rating = rating
    }
    return copy
}

func sameSession(_ a: Session, _ b: Session) -> Bool {
    return a.id == b.id
}
