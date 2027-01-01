struct Entry: Sendable { var name: String; var tags: [String]; var probe: Probe? }
actor Store {
    var entries: [String: Entry] = [:]
    var log: [String] = []
    lazy var title: String = "store \(log.count)"
    var size: Int { entries.count }
    subscript(name: String) -> Entry? { entries[name] }
    func put(_ e: Entry) { entries[e.name] = e; log.append(e.name) }
    func tag(_ name: String, _ t: String) async throws -> Int {
        guard entries[name] != nil else { throw Missing(name: name) }
        await Task.yield()
        entries[name]?.tags.append(t)
        return entries[name]?.tags.count ?? 0
    }
    func edit(_ name: String, _ body: @Sendable (inout Entry) -> Void) { if var e = entries[name] { body(&e); entries[name] = e } }
}
struct Missing: Error { let name: String }
func run(_ rounds: Int) async -> String {
    var bad = 0, missing = 0
    for r in 0..<rounds {
        let s = Store()
        for i in 0..<10 { await s.put(Entry(name: "n\(i)", tags: [], probe: Probe(i))) }
        await withTaskGroup(of: Bool.self) { g in
            for i in 0..<30 { g.addTask { do { _ = try await s.tag("n\(i % 12)", "t\(i)"); return true } catch { return false } } }
            for await ok in g where !ok { missing += 1 }
        }
        await s.edit("n1") { $0.name += "!"; $0.probe = nil }
        let e = await s["n1"], n = await s.size, t = await s.title
        if e?.name != "n1!" || e?.tags.count != 3 || n != 10 || t != "store 10" { bad += 1 }
        _ = r
    }
    return "bad \(bad) missing \(missing / max(rounds, 1))"
}
