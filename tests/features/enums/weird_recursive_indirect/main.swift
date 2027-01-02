// Deeply nested indirect enum + multi-payload + large (>64B) payload enum
indirect enum Expr {
    case lit(Int)
    case neg(Expr)
    case add(Expr, Expr)
    case mul(Expr, Expr)
}

func eval(_ e: Expr) -> Int {
    switch e {
    case .lit(let x): return x
    case .neg(let a): return -eval(a)
    case .add(let a, let b): return eval(a) + eval(b)
    case .mul(let a, let b): return eval(a) * eval(b)
    }
}

var tree: Expr = .lit(1)
for i in 2...12 {
    if i % 3 == 0 {
        tree = .mul(tree, .lit(2))
    } else if i % 2 == 0 {
        tree = .add(tree, .neg(.lit(i)))
    } else {
        tree = .add(tree, .lit(i))
    }
}
print("eval=\(eval(tree))")

struct Big {
    var a, b, c, d, e, f, g, h, i: Int64
    var sum: Int64 { a + b + c + d + e + f + g + h + i }
}

enum Multi {
    case none
    case small(Bool)
    case med(Int, String)
    case big(Big)
    case pair(String, [Int])
}

func score(_ m: Multi) -> Int {
    switch m {
    case .none: return -1
    case .small(let b): return b ? 1 : 0
    case .med(let n, let s): return n + s.count
    case .big(let b): return Int(b.sum)
    case .pair(let s, let xs): return s.count * 10 + xs.reduce(0, +)
    }
}

let ms: [Multi] = [
    .none,
    .small(true),
    .small(false),
    .med(10, "abc"),
    .big(Big(a: 1, b: 2, c: 3, d: 4, e: 5, f: 6, g: 7, h: 8, i: 9)),
    .pair("xy", [3, 4, 5]),
]
print(ms.map { "\(score($0))" }.joined(separator: ","))
