func eq<T: Equatable>(
    _ a: @autoclosure () throws -> T,
    _ b: @autoclosure () throws -> T
) rethrows -> Bool {
    try a() == b()
}

func makeOpt(_ s: String, _ flag: Bool) -> String? {
    flag ? s : nil
}

func runChecks() -> [Bool] {
    let name = "alpha"
    let r: Range<Int>? = 0..<2
    let slice: (Range<Int>) -> String = { _ in "alpha" }
    return [
        eq(name, r.map(slice)),
        eq(name, makeOpt("alpha", true)),
        eq(name, makeOpt("alpha", false)),
        eq(makeOpt("beta", true), "beta"),
    ]
}
