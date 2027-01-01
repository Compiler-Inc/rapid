struct Line {
    var text: String
    var amount: Int
    var rush: Bool
}

func makeLine(item: Int, quantity: Int8, rush: Bool) async -> Line {
    let price = await unitPrice(of: item)
    let text = await label(for: item, urgent: rush)
    return Line(text: text, amount: price * Int(quantity), rush: rush)
}

func scaled(_ line: Line) async -> [Double] {
    return await store(Double(line.amount) / 4, into: [0.5, -1])
}
