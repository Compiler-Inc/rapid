enum Shape { case dot, line(Int), box(w: Int, h: Int) }
enum E: Error { case bad(Int), worse }
struct S {}; func quiet(_ x: Int) {};  func note(_ x: Int) throws {}
func area(_ s: Shape, _ x: Int) -> Int {
    switch s {
    case .dot: return x
    case .line(let n) where n == x: fallthrough
    case .line: return x
    case let .box(w, h): return w + h
    }
}
func both(_ s: Shape, _ x: Int) -> Int {
    switch s {
    case .line(let v), .box(let v, _): return v
    case let all: return x
    }
}
func pairOf(_ p: (Int, Int)) -> Int { return pairOf(p) }
func whole(_ s: Shape, _ x: Int) -> Int {
    if case .box(let all) = s { return pairOf(all) }
    return x
}
func inside(_ s: Shape?, _ x: Int) -> Int {
    switch s {
    case .dot?: return x
    case .line(let n): return n
    case nil: return x
    default: return x
    }
}
func bools(_ b: Bool?, _ x: Int) -> Int {
    switch b {
    case true: return x
    case false: return x
    case .none: return x
    case .some(let c): return x
    }
}
func casts(_ v: Any, _ x: Int) -> Int {
    switch v {
    case is Int: return x
    case is S: return x
    case _: return x
    }
}
func pairs(_ p: (Int, Int), _ y: Int) -> Int {
    switch p {
    case (let a, _) where a == y: return a
    case let (a, b): return a + b
    }
}
func compares(_ x: Int, _ y: Int) -> Int {
    switch x {
    case y: return x
    default: return y
    }
}
func errors(_ x: Int) -> Int {
    do {
        try note(x)
    } catch E.bad(let n) {
        return n
    } catch is E {
        return x
    } catch {
        return x
    }
}
func optionals(_ list: [Int?], _ x: Int) {
    for case let n? in list where n == x { quiet(n) }
}
func taken(_ p: (Int, (Int, Int))) -> Int {
    let (a, (b, _)) = p
    return a + b
}
