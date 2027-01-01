func intLiteralFloatMembers() -> (Bool, Bool, Bool, Bool, Bool, Bool, Int) {
    let a: Double = 1.nextDown
    let b: Double = 0.nextUp
    let c = 1.nextDown
    let d = 0.nextUp
    let e = (-1).nextUp
    let f = 1.rounded()
    let g = 1.bitWidth
    return (
        a == 1.0.nextDown,
        b == 0.0.nextUp,
        c == 1.0.nextDown,
        d == 0.0.nextUp,
        e == (-1.0).nextUp,
        f == 1.0,
        g
    )
}
