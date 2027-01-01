func read(_ s: Source) -> String {
    switch s {
    case .local(let path): return "local " + path
    case .remote(let path): return "remote " + path
    case .missing: return "missing"
    }
}

func read(_ a: Amount) -> Int {
    switch a {
    case .coins(let n): return n
    case .notes(let n): return n * 100
    }
}
