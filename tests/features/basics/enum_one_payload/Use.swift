func value(_ grade: Grade) -> Int {
    switch grade {
    case .none: return -7
    case .points(let n): return n
    }
}

func graded(_ n: Int) -> Grade {
    return n < 0 ? .none : .points(n * 10)
}
