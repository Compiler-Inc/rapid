func parsed(_ text: String) -> Int? {
    return Int(text)
}

func doubledText(_ text: String?) -> String? {
    return text.map { $0 + $0 }
}

func number(from text: String?) -> Int? {
    return text.flatMap { Int($0) }
}

func scaled(_ value: Int?, by factor: Double) -> Double? {
    return value.map { Double($0) * factor }
}
