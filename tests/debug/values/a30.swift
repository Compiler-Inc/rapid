indirect enum Expr { case num(Int), add(Expr, Expr), mul(Expr, Expr) }
func eval(_ e: Expr) -> Int { switch e { case let .num(n): return n; case let .add(l, r): let a = eval(l), b = eval(r); return a + b; case let .mul(l, r): return eval(l) * eval(r) } }
@main struct M { static func main() { print(eval(.add(.num(2), .mul(.num(3), .num(4))))) } }
