struct Percentage {
    let value: Int

    init?(_ value: Int) {
        guard value >= 0 && value <= 100 else { return nil }
        self.value = value
    }
}

struct Seat {
    let row: String
    let number: Int
    let price: Double

    init?(code: String, price: Double) {
        let parts = code.split(separator: "-")
        guard parts.count == 2 else { return nil }
        row = String(parts[0])
        guard let number = Int(parts[1]) else { return nil }
        self.number = number
        self.price = price
        if price < 0 { return nil }
    }

    init?(row: String, percent: Int) {
        guard let percentage = Percentage(percent) else { return nil }
        self.init(code: "\(row)-\(percentage.value)", price: 1.5)
    }
}
