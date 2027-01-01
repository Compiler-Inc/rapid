func squares(_ n: Int) async -> [Int] {
    var out: [Int] = []
    for await x in upTo(n).map({ $0 * $0 }) { out.append(x) }
    return out
}
func evens(_ n: Int) async -> [String] {
    var out: [String] = []
    for await x in upTo(n).filter({ $0 % 2 == 0 }).map({ "n\($0)" }) { out.append(x) }
    return out
}
func numbers(_ words: [String]) async -> Int {
    let s = AsyncStream<String> { c in
        for w in words { c.yield(w) }
        c.finish()
    }
    var sum = 0
    for await v in s.compactMap({ Int($0) }) { sum += v }
    return sum
}
