import CoreFoundation

func genericNegOne<T: FloatingPoint>() -> T { return -1 }
func genericNegHundred<T: SignedNumeric>() -> T { return -100 }
func genericTwoHundred<T: ExpressibleByIntegerLiteral>() -> T { return 200 }
func genericHexFloat<T: BinaryFloatingPoint>() -> T { return -0x1.0p-14 }

func float16Literals() {
    let a: Float16 = -1
    let b: Float16 = -0
    let c: Float16 = -0.0
    let d: Float16 = 65504
    let e: Float16 = 65519
    let f: Float16 = -65519
    let g: Float16 = 0x1.0p-14
    let h: Float16 = -0x1.ffcp15
    let i: Float16 = 0x1p-24
    print(a.bitPattern, b.bitPattern, c.bitPattern, d.bitPattern, e.bitPattern, f.bitPattern)
    print(g.bitPattern, h.bitPattern, i.bitPattern)
}

func negativeAndHexFloats() {
    let fa: Float = -1
    let fb: Float = -9223372036854775809
    let fc: Float = 340282356779733661637539395458142568447
    let fd: Float = -340282356779733661637539395458142568447
    let fe: Float = 0x1.0p-126
    print(fa.bitPattern, fb.bitPattern, fc.bitPattern, fd.bitPattern, fe.bitPattern)

    let da: Double = -1
    let db: Double = -9223372036854775808
    let dc: Double = -9223372036854775809
    let dd: Double = 0x1.0p-1022
    let cg1: CGFloat = -1
    let cg2: CGFloat = 0x1.8p2
    print(da.bitPattern, db.bitPattern, dc.bitPattern, dd.bitPattern, cg1, cg2)
}

func genericLiterals() {
    let g1: Float16 = genericNegOne()
    let g2: Float = genericNegOne()
    let g3: Double = genericNegOne()
    let g4: Int = genericNegHundred()
    let g5: Int128 = genericNegHundred()
    let g6: Double = genericNegHundred()
    let g7: Int = genericTwoHundred()
    let g8: UInt8 = genericTwoHundred()
    let g9: Float16 = genericTwoHundred()
    let g10: Float16 = genericHexFloat()
    let g11: Float = genericHexFloat()
    let g12: Double = genericHexFloat()
    print(g1.bitPattern, g2.bitPattern, g3.bitPattern, g4, g5, g6)
    print(g7, g8, g9.bitPattern, g10.bitPattern, g11.bitPattern, g12.bitPattern)
}
