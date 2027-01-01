struct Pair<A, B> {
    var a: A
    var b: B
    init(_ a: A, _ b: B) { self.a = a; self.b = b }
}

func leftOut() {
    let counts: [String: _] = ["a": 1]
    let halves = Array<_>([1.5, 2.5])
    let some: _? = 3
    let pair = Pair<Int, _>(4, "four")
    let both: (_, Int) = ("x", 5)
    let nested: [Pair<_, [_]>] = [Pair("k", [UInt8(7)])]
    let set: Set<_> = [1, 2, 2]
    print(counts["a"]! + 1, halves[0], some ?? 0, pair.b, both.0, nested[0].b[0], set.count)
    print(type(of: counts), type(of: halves), type(of: some), type(of: pair), type(of: both), type(of: nested), type(of: set))
}
