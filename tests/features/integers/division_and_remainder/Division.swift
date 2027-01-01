func parts(_ a: Int, _ b: Int) -> String {
    return "\(a / b) \(a % b)"
}

func wrappedIndex(_ index: Int, count: Int) -> Int {
    let remainder = index % count
    return remainder < 0 ? remainder + count : remainder
}

func narrowParts(_ a: Int8, _ b: Int8) -> (Int8, Int8) {
    return (a / b, a % b)
}

func half(_ value: Int32) -> Int32 {
    return value / 2
}
