func pipeline(_ name: String) -> ((Int) -> Int)? {
    switch name {
    case "scale":
        return multiplier(6)
    case "shift":
        return { $0 - 40 }
    case "both":
        return compose(multiplier(-2), { $0 + 5 })
    default:
        return nil
    }
}

func repeated(_ count: Int, _ change: @escaping (Int) -> Int) -> (Int) -> Int {
    var result: (Int) -> Int = { $0 }
    for _ in 0..<count {
        result = compose(change, result)
    }
    return result
}
