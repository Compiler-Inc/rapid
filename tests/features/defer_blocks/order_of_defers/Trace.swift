final class Trace {
    private(set) var lines: [String] = []

    func add(_ line: String) {
        lines.append(line)
    }
}

func nested(_ trace: Trace) {
    defer { trace.add("first registered, last run") }
    defer { trace.add("second registered") }
    do {
        defer { trace.add("inner scope") }
        trace.add("inside")
    }
    trace.add("body end")
}

func early(_ trace: Trace, _ n: Int) -> Int {
    defer { trace.add("always \(n)") }
    if n < 0 {
        return -100
    }
    defer { trace.add("only when positive \(n)") }
    if n > 50 {
        return n / 2
    }
    return n * 3
}
