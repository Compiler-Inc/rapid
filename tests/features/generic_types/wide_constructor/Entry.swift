struct Entry<A, B, C, D, E, F, G, H, I, J> {
    struct Payload {
        let label: I
        let amount: J
    }

    let source: A
    let payload: Payload

    init(_ a: A, _ b: B, _ c: C, _ d: D, _ e: E, _ f: F, _ g: G, _ h: H, _ i: I, _ j: J) {
        source = a
        payload = Payload(label: i, amount: j)
    }
}

func assemble<A, B, C, D, E, F, G, H, I, J>(
    _ a: A, _ b: B, _ c: C, _ d: D, _ e: E, _ f: F, _ g: G, _ h: H, _ i: I, _ j: J
) -> Entry<A, B, C, D, E, F, G, H, I, J> {
    Entry(a, b, c, d, e, f, g, h, i, j)
}

func exchange<X, Y>(_ first: X, _ second: Y) -> Entry<Int, Int, Int, Int, Int, Int, Int, Int, Y, X>.Payload {
    Entry<Int, Int, Int, Int, Int, Int, Int, Int, Y, X>.Payload(label: second, amount: first)
}
