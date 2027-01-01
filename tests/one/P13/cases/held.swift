class Box {}
func save(_ f: @escaping () -> Int) {}
func take(_ f: () -> Int) -> Int { return f() }
func mk() -> Box { return Box() }
func look(_ b: Box) -> Int { return 1 }
func unused(_ x: Int) { save { [a = mk()] in x } }
func second() { save { [a = mk(), b = mk()] in look(a) } }
func first() { save { [a = mk(), b = mk()] in look(b) } }
func weakly(_ b: Box, _ x: Int) { save { [weak b] in x } }
func nested(_ b: Box) { save { [b] in take { look(b) } } }
enum Pair { case two(x: Int, y: Int) }
func swapped(_ p: Pair, _ x: Int) -> Int {
    if case .two(y: let a, x: let b) = p { return b }
    return x
}
func written(_ o: Int?, _ x: Int) -> Int {
    if let y: Int = o { return y }
    return x
}
extension Box {
    func clauses(_ o: Box?) -> Box {
        switch o {
        case let self?: return self
        default: return self
        }
    }
}
func swapped(_ t: (x: Int, y: Int)) -> Int {
    let (y: a, x: b) = t
    return b
}
