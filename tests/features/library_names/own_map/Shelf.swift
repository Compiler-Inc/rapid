/// `map`, `filter`, `contains`, `first` and `reduce` that do not do what those of a sequence do.
struct Shelf<Item> {
    var item: Item
    var label: String

    func map<Other>(_ change: (Item) -> Other) -> Shelf<Other> {
        Shelf<Other>(item: change(item), label: label + "'")
    }
    func filter(_ test: (Item) -> Bool) -> Bool { !test(item) }
    func contains(_ low: (Item) -> Bool, _ high: (Item) -> Bool) -> Int {
        (low(item) ? 1 : 0) + (high(item) ? 2 : 0)
    }
    var first: String { "first " + label }
    func reduce(_ join: (Item, Item) -> Item) -> Item { join(item, item) }
    func sorted(by name: String) -> String { name + label }
}

func shelves() -> [String] {
    let shelf = Shelf(item: 21, label: "x")
    let words = shelf.map { "<\($0)>" }.map { $0 + "!" }
    return [
        words.item, words.label, "\(shelf.filter { $0 > 3 })",
        "\(shelf.contains({ $0 > 20 }, { $0 < 3 }))", shelf.first,
        "\(shelf.reduce { $0 * $1 })", shelf.sorted(by: "z"),
    ]
}
