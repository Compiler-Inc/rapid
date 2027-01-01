func label(_ on: Bool) -> () -> String { on ? { "on" } : { "off" } }
func scaled(_ up: Bool, _ n: Int) -> Int {
    let f: (Int) -> Int = up ? { $0 * 2 } : { $0 - 2 }
    return f(n)
}
func counter() -> (up: () -> Int, down: (Int) -> Int) {
    var n = 10
    return ({ n += 1; return n }, { n -= $0; return n })
}
func both() -> Int {
    let (a, b): ((Int) -> Int, () -> Int) = ({ $0 + 1 }, { 5 })
    let pair = (double: { (x: Int) in x * 2 }, n: 3)
    return a(1) + b() + pair.double(pair.n)
}
func maybe(_ on: Bool) -> (() -> Int)? { on ? { 4 } : nil }
