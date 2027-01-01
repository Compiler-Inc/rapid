func testSets() {
    var a: Set<Int> = []
    var b: Set<Int> = []
    for i in 0..<50 { a.insert(i * 2) }
    for i in 0..<50 { b.insert(i * 3) }
    a.insert(Int.min); b.insert(Int.max)
    let u = a.union(b)
    let inter = a.intersection(b)
    let sym = a.symmetricDifference(b)
    let sub = a.subtracting(b)
    print("iset:\(u.count),\(inter.count),\(sym.count),\(sub.count),\(inter.isSubset(of: a)),\(sub.isDisjoint(with: b))")

    let sA: Set<String> = [
        "",
        "short",
        "123456789012345",
        "1234567890123456",
        "long_string_exceeding_small_inline_buffer_1",
        "café",
        "🚀"
    ]
    let sB: Set<String> = [
        "short",
        "1234567890123456",
        "long_string_exceeding_small_inline_buffer_2",
        "cafe\u{0301}",
        "other"
    ]
    let su = sA.union(sB)
    let si = sA.intersection(sB)
    let ss = sA.symmetricDifference(sB)
    let sd = sA.subtracting(sB)
    print("sset:\(su.count),\(si.count),\(ss.count),\(sd.count)")
    print("sset_sorted:\(Array(si).sorted().joined(separator: ","))")
}

testSets()
