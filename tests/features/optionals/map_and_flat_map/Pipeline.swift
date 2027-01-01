struct Size {
    var width: Int
    var height: Int8
}

func size(_ text: String?) -> Size? {
    return number(from: text).map { Size(width: $0, height: -3) }
}

func reciprocal(_ text: String?) -> Double? {
    return number(from: text)
        .flatMap { $0 == 0 ? nil : 1 / Double($0) }
}

func total(_ texts: [String]) -> Int {
    return texts.compactMap { parsed($0) }.reduce(0, +)
}
