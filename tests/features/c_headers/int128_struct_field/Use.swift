import Int128Struct

func runInt128Struct() -> String {
    let d = i128_make(0x1122334455667788, 0x99aabbccddeeff00)
    let s = i128_make_signed(-1, -42)
    let m = i128_make_mixed(77, 101, 202)
    var o = Outer128()
    o.tag = 3
    o.word = d
    let p = Ptr128()
    let optP: OpaquePointer? = p.p
    _ = (UDoubleWord(), IDoubleWord(), Arr128(), Alias128(), optP)

    return "\(MemoryLayout<DoubleWord>.size) \(MemoryLayout<DoubleWord>.alignment) " +
           "\(MemoryLayout<SignedDoubleWord>.size) \(MemoryLayout<SignedDoubleWord>.alignment) " +
           "\(MemoryLayout<Mixed128>.size) \(MemoryLayout<Mixed128>.alignment) " +
           "\(MemoryLayout<Outer128>.size) \(MemoryLayout<Outer128>.alignment) " +
           "\(MemoryLayout<Arr128>.size) \(MemoryLayout<Arr128>.alignment) " +
           "\(MemoryLayout<Ptr128>.size) \(MemoryLayout<Alias128>.size) " +
           "\(String(i128_lo(d), radix: 16)) \(String(i128_hi(d), radix: 16)) " +
           "\(i128_signed_hi(s)) \(m.a) \(i128_mixed_a(m)) \(i128_mixed_b_lo(m)) \(i128_mixed_b_hi(m)) \(o.tag)"
}
