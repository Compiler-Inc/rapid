// Narrow ints, wrapping ops, overshifts, sign extension, bit counts
func testInt8() {
    let max8: Int8 = Int8.max
    let min8: Int8 = Int8.min
    let w1 = max8 &+ 1
    let w2 = min8 &- 1
    let w3 = Int8(16) &* Int8(16)
    let sh1 = Int8(1) &<< 7
    let sh2 = Int8(1) &<< 8
    let sh3 = Int8(-128) &>> 3
    print("i8: \(w1) \(w2) \(w3) \(sh1) \(sh2) \(sh3) \(min8.leadingZeroBitCount) \(max8.nonzeroBitCount)")
}

func testUInt16() {
    let u: UInt16 = 0x1234
    let r = (u &<< 4) | (u &>> 12)
    let s = u.byteSwapped
    let sub = UInt16(0) &- 1
    print("u16: \(r) \(s) \(sub) \(UInt16(0).leadingZeroBitCount) \(u.trailingZeroBitCount) \(u.nonzeroBitCount)")
}

func testInt32() {
    let a: Int32 = -1
    let b: UInt32 = UInt32(bitPattern: a)
    let c = Int32(truncatingIfNeeded: Int64(0x1_0000_0000) + Int64(-42))
    let d = Int32.min &+ Int32.min
    let e = Int32.min &* -1
    print("i32: \(b) \(c) \(d) \(e) \(c &>> 35)")
}

testInt8()
testUInt16()
testInt32()
