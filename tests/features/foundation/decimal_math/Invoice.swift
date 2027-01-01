import Foundation

struct Invoice {
    var lines: [(quantity: Int, price: Decimal)]
    var taxPercent: Decimal

    var subtotal: Decimal {
        return lines.reduce(Decimal(0)) { $0 + Decimal($1.quantity) * $1.price }
    }

    var total: Money {
        let tax = subtotal * taxPercent / 100
        return Money(amount: subtotal + tax, currency: "EUR")
    }
}

func price(_ text: String) -> Decimal {
    return Decimal(string: text, locale: Locale(identifier: "en_US_POSIX")) ?? -1
}
