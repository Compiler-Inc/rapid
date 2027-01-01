func loop(_ trace: Trace, _ values: [Int]) -> Int {
    var sum = 0
    for value in values {
        defer { trace.add("done \(value)") }
        if value == 0 { continue }
        if value == 9 { break }
        sum += early(trace, value)
        trace.add("sum \(sum)")
    }
    return sum
}

func conditional(_ trace: Trace, _ flag: Bool) {
    if flag {
        defer { trace.add("leaving if") }
        trace.add("in if")
    }
    trace.add("after if")
}
