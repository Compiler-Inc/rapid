class Shelf<Item> {
    var items: [Item]
    let label: String

    init(items: [Item], label: String) {
        self.items = items
        self.label = label
    }

    init?(only item: Item?, label: String) {
        guard let item else { return nil }
        items = [item]
        self.label = label
    }

    convenience init(label: String) { self.init(items: [], label: label) }
}
