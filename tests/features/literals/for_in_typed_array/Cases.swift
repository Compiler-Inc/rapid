struct ValBox<T> {
    var value: T
}

extension ValBox where T: BinaryFloatingPoint {
    static var zero: ValBox<T> { ValBox(value: 0) }
    static var one: ValBox<T> { ValBox(value: 1) }
}

func sumGeneric<T: BinaryFloatingPoint>(_ type: T.Type) -> T {
    var total: T = 0
    for item: ValBox<T> in [.zero, .one, .one] {
        total += item.value
    }
    return total
}

func sumTyped() -> Double {
    var total = 0.0
    for d: Double in [1, 2, 3] {
        total += d
    }
    var count = 0
    for o: Int? in [1, nil, 2] {
        if let o { count += o }
    }
    var mixed = 0
    for a: Any in [1, 2.5, "ok"] {
        if a is Int { mixed += 1 }
        if a is Double { mixed += 10 }
        if a is String { mixed += 100 }
    }
    return total + Double(count * 10) + Double(mixed)
}
