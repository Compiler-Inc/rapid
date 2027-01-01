enum E11 { case none, one(Int), two(a: Int, b: String), three(E211), four((Int, Int)); indirect case rec(E11) }
enum E211: String { case p, q = "Q" }
enum G11<T> { case some(T), pair(T, T), empty }
func runMirrorEnum() {
    let v: [Any] = [E11.none, E11.one(1), E11.two(a: 1, b: "b"), E11.three(.q), E11.four((1, 2)), E11.rec(.rec(.one(4))), E211.q, G11<Int>.empty, G11.some("s"), G11.pair(1.5, 2)]
    for e in v { let m = Mirror(reflecting: e); print(e, m.displayStyle!, m.children.map { "\($0.label ?? "-"): \($0.value)" }); debugPrint(e) }
}
