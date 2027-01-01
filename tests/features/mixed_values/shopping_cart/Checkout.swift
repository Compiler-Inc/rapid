extension Cart {
    var subtotal: Price {
        var sum = Price.zero
        for item in items {
            sum += item.total
        }
        return sum
    }

    var total: Price {
        let full = subtotal
        switch discount {
        case .none:
            return full
        case .percent(let percent):
            return Price(cents: full.cents - full.cents * percent / 100)
        case .fixed(let amount, let minimum) where full.cents >= minimum.cents:
            return full + amount * -1
        case .fixed:
            return full
        }
    }
}

func lines(_ cart: Cart) -> [String] {
    return cart.items.map { item in
        "\(item.count) x \(item.name) = \(item.total.cents)" + (item.note.map { " (\($0))" } ?? "")
    }
}
