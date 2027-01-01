final class PriceHolder: Holder<Double> {
    let currency: String

    init(price: Double, currency: String) {
        self.currency = currency
        super.init(value: price, shelf: 9)
    }

    override func label() -> String {
        return super.label() + " \(value) \(currency)"
    }
}

final class NamedHolder<Value>: CountingHolder<Value> {
    var name = "unnamed"

    override func label() -> String {
        return "\(name) \(changes) on " + super.label()
    }
}

func labels<Value>(_ holders: [Holder<Value>]) -> [String] {
    return holders.map { $0.label() }
}
