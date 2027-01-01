final class Item {
    let name: String

    init(_ name: String) {
        self.name = name
    }

    deinit {
        print("item \(name) gone")
    }
}

class Crate {
    let number: Int
    var first: Item
    var second: Item?
    var rest: [Item]

    init(number: Int, first: Item, second: Item?, rest: [Item]) {
        self.number = number
        self.first = first
        self.second = second
        self.rest = rest
    }

    deinit {
        print("crate \(number) gone")
    }
}
