/// Functions of the library keep the convention that their interface says, also with NonisolatedNonsendingByDefault here.
func one() async -> Int { 1 }
actor Count {
    var n = 0
    func next() -> Int? { n += 1; return n < 4 ? n : nil }
    func all() async -> [Int] {
        var found: [Int] = []
        for await x in AsyncStream(unfolding: { await self.next() }) { found.append(x) }
        return found
    }
}
public func report() async -> [String] {
    let first = Count(), second = Count(), asked: @Sendable () async -> Int? = { await second.next() }
    var lines: [String] = []
    for await x in AsyncStream(unfolding: { await first.next() }) { lines.append("\(x)") }
    for await x in AsyncStream(unfolding: asked) { lines.append("\(await one() + x)") }
    lines.append("\(await Count().all()) \(await Task { await one() }.value)")
    let handled = await withTaskCancellationHandler { await one() } onCancel: { }
    lines.append("\(handled)")
    return lines
}
