// The callers stand in another file, so that they know the types of the defaults without the bodies.
func bounds() {
    let small: Int8 = wh()
    print(small, wh(6), wh() as UInt64, two(1, 4.0) as String)
    print(Vec<Double>().x, Vec<Int16>().plus(), Vec<Float>.one().x, Vec(x: 2.5).plus(), Vec<UInt8>().mix(Int32(5)))
    if case .v(let d) = Opt<Double>.v() { print(d) }
    if case .many(let a) = Opt<UInt8>.many() { print(a) }
    print(Cls<Float>().t, Cls<Double>().t, Cls(2.5).t)
}
func strings() {
    let text: String = pieces(), part: Substring = pieces()
    print(text, part, refined() as String, refined() as Substring)
    let whole: String = joined()
    print(whole)
}
func numbers() {
    let h: Double = half(), s: Int = sum(), f: Float = larger()
    print(h, s, f, larger(9 as Int8), none() as Int? as Any, [2.5, made()], [made(), 3 as UInt8])
}
