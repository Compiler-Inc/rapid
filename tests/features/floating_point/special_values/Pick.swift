func largest(_ values: [Double]) -> Double {
    var best = -Double.infinity
    for value in values where !value.isNaN {
        if value > best {
            best = value
        }
    }
    return best
}

func kinds(_ values: [Double]) -> [String] {
    return values.map { kind($0) }
}

func bits(_ value: Float) -> UInt32 {
    return value.bitPattern
}
