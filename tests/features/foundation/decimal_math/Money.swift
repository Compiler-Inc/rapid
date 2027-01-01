import Foundation

struct Money: Equatable, Comparable {
    var amount: Decimal
    var currency: String

    static func < (left: Money, right: Money) -> Bool {
        return left.amount < right.amount
    }

    static func + (left: Money, right: Money) -> Money {
        return Money(amount: left.amount + right.amount, currency: left.currency)
    }

    func rounded(_ places: Int, _ mode: Decimal.RoundingMode = .bankers) -> Money {
        var source = amount
        var result = Decimal()
        NSDecimalRound(&result, &source, places, mode)
        return Money(amount: result, currency: currency)
    }

    var text: String { "\(amount) \(currency)" }
}
