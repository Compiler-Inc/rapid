func unitPrice(of item: Int) async -> Int {
    return item * 7 + 2
}

func label(for item: Int, urgent: Bool) async -> String {
    return urgent ? "item \(item) now" : "item \(item)"
}

func store(_ value: Double, into values: [Double]) async -> [Double] {
    return values + [value]
}
