// Nested tuple/enum/optional/range/as pattern matching with guards & value bindings
enum Kind { case num(Int), str(String), flag(Bool) }

func classify(_ a: Kind?, _ b: Int) -> String {
    switch (a, b) {
    case (nil, let x) where x < 0: return "nil-neg:\(x)"
    case (nil, 0...5): return "nil-small"
    case (nil, _): return "nil-other"
    case (.some(.num(0)), _): return "zero"
    case (.some(.num(let n)), let m) where n == m: return "match:\(n)"
    case (.some(.num(let n)), 10..<20): return "teen:\(n)"
    case (.some(.str(let s)), let m) where s.count == m: return "len:\(s)"
    case (.some(.flag(true)), let m): return "T:\(m)"
    case (.some(.flag(false)), _): return "F"
    default: return "def"
    }
}

let pairs: [(Kind?, Int)] = [
    (nil, -3), (nil, 2), (nil, 99),
    (.num(0), 5), (.num(7), 7), (.num(2), 15), (.num(2), 3),
    (.str("abc"), 3), (.str("ab"), 5),
    (.flag(true), 8), (.flag(false), 8)
]
print(pairs.map { classify($0.0, $0.1) }.joined(separator: ","))
