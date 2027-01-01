final class Ledger {
    private(set) var entries: [String] = []
    private(set) var skipped = 0

    func record(_ order: Order) {
        guard order.quantity != 0 else { return }
        entries.append(validate(order))
    }

    func recordAll(_ orders: [Order]) {
        for order in orders {
            guard let price = order.price, price >= 0 else {
                skipped += 1
                continue
            }
            record(order)
        }
    }
}

func average(_ values: [Int]) -> Int? {
    guard !values.isEmpty else { return nil }
    var sum = 0
    for value in values { sum += value }
    return sum / values.count
}
