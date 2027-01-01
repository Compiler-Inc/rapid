func blend(_ a: Int8, _ b: UInt16, _ c: Int32) -> Int {
    return Int(a) + Int(b) + Int(c)
}

func low(_ n: Int) -> UInt8 {
    return UInt8(n & 0xff)
}
