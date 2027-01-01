enum ParseErr: Error {
    case badByte
    case tooShort
}

@inline(never)
func throwWithDeadTupleOverflow(_ bytes: [UInt8], _ start: Int, _ stop: Int) throws -> Int {
    var i = start
    var acc = 0
    while i < bytes.count && i < stop {
        let b = bytes[i]
        if b == 33 { throw ParseErr.badByte }
        let next = i + 1
        acc = acc + Int(b) + (next & 7)
        i = next
    }
    if i == start { throw ParseErr.tooShort }
    return acc
}

struct BigFrame {
    var a: (Int, Int, Int, Int, Int, Int, Int, Int) = (1, 2, 3, 4, 5, 6, 7, 8)
    var b: (Int, Int, Int, Int, Int, Int, Int, Int) = (9, 10, 11, 12, 13, 14, 15, 16)
}

@inline(never)
func mutateBig(_ x: inout BigFrame, _ v: Int) {
    x.a.0 &+= v
    x.b.7 &+= v &* 2
}

@inline(never)
func largeFrameDisjointAddrs(_ n: Int) -> Int {
    var f0 = BigFrame()
    var f1 = BigFrame()
    var f2 = BigFrame()
    var f3 = BigFrame()
    var f4 = BigFrame()
    var f5 = BigFrame()
    var f6 = BigFrame()
    var f7 = BigFrame()
    var f8 = BigFrame()
    var f9 = BigFrame()
    var f10 = BigFrame()
    var f11 = BigFrame()
    var f12 = BigFrame()
    var f13 = BigFrame()
    var f14 = BigFrame()
    var f15 = BigFrame()
    var f16 = BigFrame()
    var f17 = BigFrame()
    var f18 = BigFrame()
    var f19 = BigFrame()
    var f20 = BigFrame()
    var f21 = BigFrame()
    var f22 = BigFrame()
    var f23 = BigFrame()
    var f24 = BigFrame()
    var f25 = BigFrame()
    var f26 = BigFrame()
    var f27 = BigFrame()
    var f28 = BigFrame()
    var f29 = BigFrame()
    var f30 = BigFrame()
    var f31 = BigFrame()
    var f32 = BigFrame()
    var f33 = BigFrame()
    var f34 = BigFrame()
    var f35 = BigFrame()
    var f36 = BigFrame()
    var f37 = BigFrame()
    var f38 = BigFrame()
    var f39 = BigFrame()
    mutateBig(&f0, n)
    mutateBig(&f1, n + 1)
    mutateBig(&f2, n + 2)
    mutateBig(&f3, n + 3)
    mutateBig(&f4, n + 4)
    mutateBig(&f5, n + 5)
    mutateBig(&f6, n + 6)
    mutateBig(&f7, n + 7)
    mutateBig(&f8, n + 8)
    mutateBig(&f9, n + 9)
    mutateBig(&f10, n + 10)
    mutateBig(&f11, n + 11)
    mutateBig(&f12, n + 12)
    mutateBig(&f13, n + 13)
    mutateBig(&f14, n + 14)
    mutateBig(&f15, n + 15)
    mutateBig(&f16, n + 16)
    mutateBig(&f17, n + 17)
    mutateBig(&f18, n + 18)
    mutateBig(&f19, n + 19)
    mutateBig(&f20, n + 20)
    mutateBig(&f21, n + 21)
    mutateBig(&f22, n + 22)
    mutateBig(&f23, n + 23)
    mutateBig(&f24, n + 24)
    mutateBig(&f25, n + 25)
    mutateBig(&f26, n + 26)
    mutateBig(&f27, n + 27)
    mutateBig(&f28, n + 28)
    mutateBig(&f29, n + 29)
    mutateBig(&f30, n + 30)
    mutateBig(&f31, n + 31)
    mutateBig(&f32, n + 32)
    mutateBig(&f33, n + 33)
    mutateBig(&f34, n + 34)
    mutateBig(&f35, n + 35)
    mutateBig(&f36, n + 36)
    mutateBig(&f37, n + 37)
    mutateBig(&f38, n + 38)
    mutateBig(&f39, n + 39)
    return f0.a.0 + f0.b.7 + f15.a.0 + f15.b.7 + f39.a.0 + f39.b.7
}

@inline(never)
func readBitsMask(_ buf: UInt64, _ startBit: Int, _ count: Int) -> UInt64 {
    var out: UInt64 = 0
    var b = startBit
    var i = 0
    while i < count {
        let bit = (buf >> b) & 1
        out = (out << 1) | bit
        b -= 1
        i += 1
    }
    return out
}

@inline(never)
func repeatedArrayHeaderChecks(_ xs: [Int], _ idx: Int) -> Int {
    if xs[idx] < 0 {
        return xs[idx]
    }
    let l = xs[idx + 1]
    let r = xs[idx + 2]
    return l + r
}

func runChecks() {
    let data: [UInt8] = [65, 66, 67, 68, 33, 69]
    let ok = (try? throwWithDeadTupleOverflow(data, 0, 4)) ?? -1
    let bad: Int
    do {
        _ = try throwWithDeadTupleOverflow(data, 0, 6)
        bad = -99
    } catch ParseErr.badByte {
        bad = -2
    } catch {
        bad = -3
    }
    let empty: Int
    do {
        _ = try throwWithDeadTupleOverflow(data, 3, 3)
        empty = -99
    } catch ParseErr.tooShort {
        empty = -4
    } catch {
        empty = -5
    }
    print("\(ok) \(bad) \(empty)")
    print("\(largeFrameDisjointAddrs(3))")
    print("\(readBitsMask(0xB4A9_0000_0000_0001, 63, 16)) \(readBitsMask(0x1234, 65, 4))")
    print("\(repeatedArrayHeaderChecks([10, 20, 30, 40], 0)) \(repeatedArrayHeaderChecks([-7, 1, 2], 0))")
}

runChecks()
