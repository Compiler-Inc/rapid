func read(_ x: Small) -> Int {
    switch x {
    case .value: return 0
    case .first: return -1
    case .second: return -2
    case .third: return -3
    }
}

func read(_ x: Text) -> String {
    switch x {
    case .value(let s): return s
    case .blank: return "blank"
    case .secret: return "secret"
    case .broken: return "broken"
    }
}

func read(_ x: List) -> Int {
    switch x {
    case .value(let items): return items.count
    case .unknown: return -1
    case .hidden: return -2
    }
}
