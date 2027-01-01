func read(_ x: Number) -> Int {
    switch x {
    case .value(let n): return n
    case .low: return -1
    case .high: return -2
    case .lost: return -3
    }
}

func read(_ x: Real) -> Double {
    switch x {
    case .value(let n): return n
    case .none: return -1
    case .endless: return -2
    }
}

func read(_ x: Choice) -> Int {
    switch x {
    case .value(let yes): return yes ? 1 : 0
    case .later: return -1
    case .never: return -2
    case .unasked: return -3
    }
}
