@inline(never)
func addAliasThenOverflow(_ a: Int, _ b: Int) -> (Int, Bool) {
    var x = a
    x = x &+ b
    let (y, ovf) = x.addingReportingOverflow(b)
    return (x &+ y, ovf)
}

@inline(never)
func subAliasThenOverflow(_ a: Int, _ b: Int) -> (Int, Bool) {
    var x = a
    x = x &- b
    let (y, ovf) = x.subtractingReportingOverflow(b)
    return (x &- y, ovf)
}

@inline(never)
func overflowAliasThenAdd(_ a: Int, _ b: Int) -> (Int, Int) {
    var x = a
    let (_, ovf) = x.addingReportingOverflow(b)
    x = x &+ b
    let z = x &+ b
    return (ovf ? -z : z, x)
}

@inline(never)
func overflowStoreBeforeBranch(_ a: Int, _ b: Int) -> Int {
    let (s, ovf) = a.addingReportingOverflow(b)
    var saved: UInt8 = 0
    if ovf {
        saved = 1
    }
    let k = s &+ Int(saved)
    return ovf ? k &+ 100 : k
}

@inline(never)
func overflowUsedBeforeBranch(_ a: Int, _ b: Int) -> Int {
    let (s, ovf) = a.addingReportingOverflow(b)
    let t = s &* 3
    let u = a &+ b
    if ovf {
        return t
    }
    return u &+ t
}

func runOverflowChecks() {
    let r1 = addAliasThenOverflow(10, 7)
    let r2 = addAliasThenOverflow(Int.max - 5, 10)
    let r3 = subAliasThenOverflow(20, 9)
    let r4 = subAliasThenOverflow(Int.min + 5, 10)
    let r5 = overflowAliasThenAdd(10, 7)
    let r6 = overflowAliasThenAdd(Int.max - 5, 10)
    let r7 = overflowStoreBeforeBranch(Int.max - 1, 5)
    let r8 = overflowStoreBeforeBranch(12, 30)
    let r9 = overflowUsedBeforeBranch(Int.max - 1, 5)
    let r10 = overflowUsedBeforeBranch(12, 30)
    print("\(r1.0) \(r1.1) \(r2.0) \(r2.1)")
    print("\(r3.0) \(r3.1) \(r4.0) \(r4.1)")
    print("\(r5.0) \(r5.1) \(r6.0) \(r6.1)")
    print("\(r7) \(r8) \(r9) \(r10)")
}

runOverflowChecks()
