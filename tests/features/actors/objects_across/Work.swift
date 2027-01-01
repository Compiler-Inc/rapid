final class Job: @unchecked Sendable {
    let p: Probe
    weak var owner: Owner?
    var done: (@Sendable (Int) async -> Void)?
    init(_ i: Int, _ o: Owner) { p = Probe(i); owner = o }
    func go() async { await done?(p.id); done = nil }
}
actor Owner {
    private var jobs: [Job] = []
    private(set) var sum = 0
    let p = Probe(-1)
    func add(_ i: Int) -> Job { let j = Job(i, self); j.done = { [weak self] v in await self?.finished(v) }; jobs.append(j); return j }
    func finished(_ v: Int) { sum += v }
    func clear() { jobs.removeAll() }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let o = Owner()
        await withTaskGroup(of: Void.self) { g in for i in 0..<20 { g.addTask { let j = await o.add(i); await j.go(); if j.owner == nil { fatalError() } } } }
        if await o.sum != 190 { bad += 1 }
        await o.clear()
    }
    return "bad \(bad)"
}
