func copyAll<S: Sequence>(_ seq: S) -> [S.Element] {
    var state: (it: S.Iterator, count: Int)!
    let cap = seq.underestimatedCount
    var out = Array<S.Element>(unsafeUninitializedCapacity: cap) { buf, count in
        state = seq._copyContents(initializing: buf)
        count = state.count
    }
    let copied = state.count
    while let item = state.it.next() {
        out.append(item)
    }
    _ = copied
    return out
}

func checkIuoTuple() -> String {
    let a = copyAll([10, 20, 30])
    var p: (first: Int, second: String)!
    p = (4, "ok")
    p.first += 1
    return "\(a) \(p.first) \(p.second)"
}
