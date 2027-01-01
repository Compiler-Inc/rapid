func halves(_ n: Int) async -> (Int, String)? {
    await Task.yield()
    return n > 0 ? (n / 2, "h\(n)") : nil
}
func walk(_ start: Int) async -> [String] {
    var out: [String] = []
    var n = start
    while let (next, name) = await halves(n) {
        out.append("\(name)>\(next)")
        n = next
    }
    if let (a, b) = await halves(9) { out.append("\(a)\(b)") }
    if case let (a, b)? = await halves(3) { out.append("\(a)\(b)") }
    return out
}
func gather(_ count: Int) async -> [Int] {
    await withTaskGroup(of: (Int, Int).self) { group in
        var out = [Int](repeating: 0, count: count)
        for i in 0..<count { group.addTask { (i, i * i) } }
        while let (i, square) = await group.next() { out[i] = square }
        return out
    }
}
func first(_ pairs: [(String, Int)]) -> String {
    guard let (name, value) = pairs.first else { return "none" }
    return name + String(value)
}
