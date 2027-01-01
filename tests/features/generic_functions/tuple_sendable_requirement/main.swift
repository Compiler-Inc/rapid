struct Pair<A: Sendable, B: Sendable>: Sendable {
    let a: A
    let b: B
}

struct Wrap<T: Sendable>: Sendable {
    let v: T
}

func make<X: Sendable, Y: Sendable>(_ x: X, _ y: Y) -> Pair<X, (Y, Wrap<Y>)> {
    Pair(a: x, b: (y, Wrap(v: y)))
}

let p = make(3, "ok")
print(p.a, p.b.0, p.b.1.v)
