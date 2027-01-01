struct Price {
    var cents: Int

    static let zero = Price(cents: 0)

    static func + (left: Price, right: Price) -> Price {
        return Price(cents: left.cents + right.cents)
    }

    static func * (left: Price, count: Int) -> Price {
        return Price(cents: left.cents * count)
    }

    static func += (left: inout Price, right: Price) {
        left = left + right
    }
}

enum Discount {
    case none
    case percent(Int)
    case fixed(Price, minimum: Price)
}

struct Item {
    var name: String
    var price: Price
    var count: Int16
    var note: String?

    var total: Price { price * Int(count) }
}

struct Cart {
    private(set) var items: [Item] = []
    var discount = Discount.none

    mutating func add(_ name: String, cents: Int, count: Int16 = 1, note: String? = nil) {
        if let index = position(of: name) {
            items[index].count += count
            items[index].note = note ?? items[index].note
        } else {
            items.append(Item(name: name, price: Price(cents: cents), count: count, note: note))
        }
    }

    func position(of name: String) -> Int? {
        for (index, item) in items.enumerated() where item.name == name {
            return index
        }
        return nil
    }
}
