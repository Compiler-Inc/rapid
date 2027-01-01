// Constant arithmetic next to the edge of a type, which has to be accepted and to give these values.
struct Edge {
    let low: Int8, high: Int8
    init() { low = -128; high = 126 + 1 }
}

func edges() -> [Int] {
    let e = Edge()
    let top: UInt8 = 255
    let small = -9223372036854775808
    return [Int(e.low), Int(e.high), Int(top &+ 1), Int(top - 255), small + 1, Int(Int16.max) + 1]
}

func reported() -> [Bool] {
    let top: UInt8 = 255
    let low: Int = .min
    return [top.addingReportingOverflow(1).overflow, top.subtractingReportingOverflow(1).overflow,
            low.multipliedReportingOverflow(by: -1).overflow]
}

func shifted() -> [Int] {
    let one = 1
    return [one << 64, one << 63, one >> 64, -one >> 70, one &<< 65]
}

func neverReached(_ n: UInt8) -> UInt8 {
    if false {
        let x: UInt8 = 200
        return x + 100
    }
    guard true else { return 255 + 1 }
    return n
}

func joined(_ c: Bool) -> UInt8 {
    var n: UInt8 = 200
    if c { n = 100 }
    return n + 100
}

func counted() -> UInt8 {
    var n: UInt8 = 200
    for _ in 0..<5 { n += 10 }
    return n
}

func fractions() -> [Int] {
    [Int(255.9), Int(UInt8(255.9)), Int(Int8(-128.9)), Int(1e18), Int(-0.5)]
}
