func testDict() {
    var d: [Int: Int] = [:]
    // Negative, zero, Int.min, Int.max, power-of-2 collision-prone keys
    let special = [0, -1, 1, Int.min, Int.max, 1 << 10, 1 << 20, 1 << 30, -(1 << 20)]
    for k in special {
        d[k, default: 0] &+= 1
        d[k, default: 0] &+= 2
    }
    print("special:\(d.count),\(d[0] ?? -1),\(d[Int.min] ?? -1),\(d[Int.max] ?? -1)")

    // Insert / remove / re-insert resize storm
    for i in 0..<600 {
        let k = (i &* 64) &- 12000
        d[k, default: 0] &+= (i % 7) + 1
    }
    for i in stride(from: 0, to: 600, by: 2) {
        let k = (i &* 64) &- 12000
        _ = d.removeValue(forKey: k)
    }
    for i in 0..<300 {
        let k = (i &* 64) &- 12000
        d[k, default: 10] &+= 5
    }
    var ks = Array(d.keys)
    ks.sort()
    var chk = 0
    for k in ks {
        chk = chk &* 31 &+ (k & 0xFFFF) &+ (d[k] ?? 0)
    }
    print("storm:\(d.count),\(chk)")
}

testDict()
