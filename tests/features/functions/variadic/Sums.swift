func sum(_ values: Int..., scale: Int = 1) -> Int {
    var total = 0
    for value in values {
        total += value
    }
    return total * scale
}

func joined(_ first: String, _ others: String..., end: Bool) -> String {
    var text = first
    for other in others {
        text += "-" + other
    }
    return end ? text + "." : text
}

func average(of values: Double...) -> Double? {
    if values.isEmpty { return nil }
    return values.reduce(0, +) / Double(values.count)
}

struct Route {
    let stops: [String]

    init(_ stops: String...) {
        self.stops = stops
    }
}
