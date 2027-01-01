func result(_ step: Step) -> Int {
    switch step {
    case .add(let a, let b): return a - b
    case .scale(_, let n): return n
    case .negate(let n): return -n
    case .clear: return 1000
    case .stop: return 2000
    }
}
