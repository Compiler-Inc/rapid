struct Money: ExpressibleByIntegerLiteral, Equatable {
    var currency: Int8
    var cents: Int

    init(currency: Int8, cents: Int) {
        self.currency = currency
        self.cents = cents
    }

    init(integerLiteral value: Int) {
        self.init(currency: 7, cents: value * 100)
    }

    static func + (left: Money, right: Money) -> Money {
        return Money(currency: left.currency, cents: left.cents + right.cents)
    }

    var text: String {
        return "\(cents) in \(currency)"
    }
}
