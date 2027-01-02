// Many scalar args (stack spill), large >128B struct sret, mixed ref+scalar tuples
struct Huge {
    var f0, f1, f2, f3, f4, f5, f6, f7: Int64
    var f8, f9, f10, f11, f12, f13, f14, f15: Int64
    var f16, f17: Int64
    func checksum() -> Int64 {
        f0 + f1 * 2 + f2 * 3 + f3 * 4 + f4 * 5 + f5 * 6 + f6 * 7 + f7 * 8 +
        f8 * 9 + f9 * 10 + f10 * 11 + f11 * 12 + f12 * 13 + f13 * 14 +
        f14 * 15 + f15 * 16 + f16 * 17 + f17 * 18
    }
}

@inline(never)
func makeHuge(_ k: Int64) -> Huge {
    Huge(f0: k, f1: k+1, f2: k+2, f3: k+3, f4: k+4, f5: k+5, f6: k+6, f7: k+7,
         f8: k+8, f9: k+9, f10: k+10, f11: k+11, f12: k+12, f13: k+13,
         f14: k+14, f15: k+15, f16: k+16, f17: k+17)
}

@inline(never)
func manyArgs(
    _ a0: Int, _ a1: Int, _ a2: Int, _ a3: Int, _ a4: Int, _ a5: Int,
    _ a6: Int, _ a7: Int, _ a8: Int, _ a9: Int, _ a10: Int, _ a11: Int,
    _ f0: Double, _ f1: Double, _ f2: Double, _ f3: Double,
    _ f4: Double, _ f5: Double, _ f6: Double, _ f7: Double, _ f8: Double, _ f9: Double
) -> (Int, Int) {
    let iSum = a0 + a1*2 + a2*3 + a3*4 + a4*5 + a5*6 + a6*7 + a7*8 + a8*9 + a9*10 + a10*11 + a11*12
    let dSum = f0 + f1 + f2 + f3 + f4 + f5 + f6 + f7 + f8 + f9
    return (iSum, Int(dSum * 10))
}

@inline(never)
func swapMixed(_ t: (String, Int, (Bool, String), Huge)) -> (Huge, (String, Bool), Int, String) {
    return (t.3, (t.2.1, t.2.0), t.1 * 2, t.0 + "!")
}

let h = makeHuge(3)
print("huge=\(h.checksum())")
let m = manyArgs(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0, 4.5, 5.0)
print("many=\(m.0),\(m.1)")
let sw = swapMixed(("hi", 21, (true, "ok"), h))
print("swap=\(sw.0.checksum()) \(sw.1.0),\(sw.1.1) \(sw.2) \(sw.3)")
