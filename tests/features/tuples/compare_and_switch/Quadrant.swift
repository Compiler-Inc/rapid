func quadrant(_ x: Int, _ y: Int) -> String {
    switch (x, y) {
    case (0, 0):
        return "origin"
    case (_, 0):
        return "on x"
    case (0, let y):
        return "on y at \(y)"
    case (1..., 1...):
        return "first"
    case let (x, y) where x == y:
        return "diagonal \(x)"
    case (let x, let y):
        return "other \(x) \(y)"
    }
}

func play(_ first: Bool, _ second: Bool?) -> Int {
    switch (first, second) {
    case (true, true?): return 11
    case (true, false?): return 22
    case (false, _?): return 33
    case (_, nil): return 44
    }
}
