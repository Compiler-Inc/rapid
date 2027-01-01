let largest: Int128 = 170141183460469231731687303715884105727
let smallest: Int128 = -170141183460469231731687303715884105728
let all: UInt128 = 0xFFFF_FFFF_FFFF_FFFF_FFFF_FFFF_FFFF_FFFF
let wholeZero: Double = -0
let fractionZero: Double = -0.0
let narrowZero: Float = -0

struct Row {
    static let half: Float = 0.5
    static let big: Float = 340282346638528859811704183484516925440
    var wide: Int128 = 18446744073709551616
    var tie: Double = 9007199254740993
}

func wideNumbers() {
    print(largest, smallest, all)
    let a: Int128 = 9223372036854775808, b: UInt128 = 0b1, c: Int128 = -9223372036854775809
    print(a, b, c, Row().wide)
}

func rounding() {
    // more than 64 bits, just above and just below the middle between two values
    let above: Double = 0x20000000000001000000000000000001, below: Double = 0x20000000000000ffffffffffffffffff
    let f: Float = 0x1000001000000000000000000001, g: Float = 0x1000001000000000000000000000
    let h: Float = 16777217, i: Double = 340282366920938463463374607431768211457
    let j: Double = -36893488147419103233
    print(above.bitPattern, below.bitPattern, f.bitPattern, g.bitPattern, h.bitPattern, i.bitPattern, j.bitPattern)
    print(Row.half, Row.big, Row().tie)
}

func zeros() {
    print(wholeZero.sign, fractionZero.sign, narrowZero.sign)
    let local: Double = -0, other: Double = -0.0
    print(local.sign, other.sign, 0x1p-1074, 0x1.8p1, 1_0.5e-1)
}
