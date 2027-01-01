struct Triple {
    var a: Int
    var b: Int
    var c: Int
}

@inline(never)
func swapTriples(_ xs: inout [Triple], _ i: Int, _ j: Int) {
    xs.swapAt(i, j)
}

@inline(never)
func immOverflowCheck(_ x: Int, _ useWrap: Bool) -> Int {
    let (y, ovf) = x.addingReportingOverflow(1)
    let z = x &+ 1
    if ovf {
        return useWrap ? y : -1
    }
    return z &+ 3
}

@inline(never)
func immSubOverflowSameReg(_ x: Int) -> Int {
    var v = x
    let (_, ovf) = v.subtractingReportingOverflow(1)
    v = v &- 1
    if ovf {
        return 999
    }
    return v
}

@inline(never)
func immAddOverflowTrapPathReadsOld(_ x: Int) -> Int {
    var v = x
    let (next, ovf) = v.addingReportingOverflow(1)
    v = v &+ 1
    if ovf {
        return x &+ next
    }
    return v
}

@inline(never)
func cmpDedupLe(_ x: Int, _ y: Int) -> Int {
    if x < 0 { return -1 }
    if x == 0 { return -1 }
    if y < 0 || y == 0 { return -2 }
    return x &+ y
}

@inline(never)
func csetCopyBranch(_ bs: [UInt8], _ idx: Int) -> Int {
    var i = idx
    var count = 0
    while i < bs.count {
        let isStar = (bs[i] == 42)
        if !isStar { break }
        count &+= 1
        i &+= 1
    }
    return count
}

func runSchedPeepholeChecks() {
    var ts = [
        Triple(a: 1, b: 2, c: 3),
        Triple(a: 4, b: 5, c: 6),
        Triple(a: 7, b: 8, c: 9),
    ]
    swapTriples(&ts, 0, 2)
    print("\(ts[0].a) \(ts[0].b) \(ts[0].c) \(ts[2].a) \(ts[2].b) \(ts[2].c)")
    print("\(immOverflowCheck(10, false)) \(immOverflowCheck(Int.max, false)) \(immOverflowCheck(Int.max, true))")
    print("\(immSubOverflowSameReg(10)) \(immSubOverflowSameReg(Int.min)) \(immAddOverflowTrapPathReadsOld(Int.max))")
    print("\(cmpDedupLe(-3, 5)) \(cmpDedupLe(0, 5)) \(cmpDedupLe(4, 0)) \(cmpDedupLe(4, 5))")
    let pat: [UInt8] = [42, 42, 42, 97, 42]
    print("\(csetCopyBranch(pat, 0)) \(csetCopyBranch(pat, 3)) \(csetCopyBranch(pat, 4))")
}

runSchedPeepholeChecks()
