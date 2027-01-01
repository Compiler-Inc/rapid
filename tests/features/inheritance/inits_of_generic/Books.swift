/// Takes over the inits of the class above it, with Int for the item.
class Pages: Shelf<Int> {
    var read = 0
    var total: Int { items.reduce(0, +) }
}

class Marked: Pages {
    let mark: String

    init(mark: String) {
        self.mark = mark
        super.init(items: [mark.count, 40], label: "marked")
        read = 1
    }

    init?(last: Int?) {
        mark = "last"
        super.init(only: last, label: "one")
    }
}

class Pairs<Key>: Shelf<(Key, Int)> {
    var keys: [Key] { items.map { $0.0 } }
}
