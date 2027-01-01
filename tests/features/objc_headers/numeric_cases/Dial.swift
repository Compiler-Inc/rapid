func checkNumericCases() {
    let d = Dial(angle: ._90)
    let a: TurnAngle = ._0
    let b: TurnAngle = ._180
    let c: TurnAngle = ._270
    let m0: MixedStep = ._0
    let mc: MixedStep = ._Custom
    let ct: ClosedTurn = ._90
    let bm: BitMask = [._1, ._2, ._Custom]
    let w: WordCase = .alpha
    let du: DoubleUnder = ._Alpha
    let dud0: DoubleUnderDigit = .__0
    let dudo: DoubleUnderDigit = .__Other
    print(d.angle.rawValue, a.rawValue, b.rawValue, c.rawValue)
    print(m0.rawValue, mc.rawValue, ct.rawValue, bm.rawValue)
    print(w.rawValue, du.rawValue, dud0.rawValue, dudo.rawValue)
}
