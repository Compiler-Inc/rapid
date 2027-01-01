func open(_ x: Only) -> Int {
    switch x {
    case .value(let n): return n
    }
}

func close(_ n: Int) -> Only {
    return .value(n + 1)
}

func count(_ s: Single, _ n: Int) -> Int {
    return n
}
