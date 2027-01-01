struct Pair { var x: Int; var y: Int }

enum Multi {
    case empty
    case int(Int)
    case dbl(Double)
    case str(String)
    case pair(Pair)
}

func describe(_ m: Multi) -> String {
    switch m {
    case .empty: return "E"
    case .int(let n): return "I(\(n))"
    case .dbl(let d): return "D(\(Int(d * 10)))"
    case .str(let s): return "S(\(s))"
    case .pair(let p): return "P(\(p.x),\(p.y))"
    }
}

let ms: [Multi] = [.empty, .int(-7), .dbl(2.5), .str("hi"), .pair(Pair(x: 3, y: 4))]
print("multi:\(ms.map(describe).joined(separator: "|"))")

indirect enum Expr {
    case lit(Int)
    case neg(Expr)
    case add(Expr, Expr)
    case mul(Expr, Expr)
}

func eval(_ e: Expr) -> Int {
    switch e {
    case .lit(let n): return n
    case .neg(let a): return -eval(a)
    case .add(let a, let b): return eval(a) + eval(b)
    case .mul(let a, let b): return eval(a) * eval(b)
    }
}

func fold(_ e: Expr) -> Expr {
    switch e {
    case .lit: return e
    case .neg(let a):
        let fa = fold(a)
        if case .lit(let n) = fa { return .lit(-n) }
        return .neg(fa)
    case .add(let a, let b):
        let fa = fold(a); let fb = fold(b)
        if case .lit(let x) = fa, case .lit(let y) = fb { return .lit(x + y) }
        return .add(fa, fb)
    case .mul(let a, let b):
        let fa = fold(a); let fb = fold(b)
        if case .lit(let x) = fa, case .lit(let y) = fb { return .lit(x * y) }
        return .mul(fa, fb)
    }
}

let tree: Expr = .mul(.add(.lit(3), .neg(.lit(7))), .add(.lit(5), .lit(1)))
let folded = fold(tree)
print("ast:\(eval(tree)),\(eval(folded))")
