actor Loader {
    let name: String
    private var parts: [Probe] = []
    init(_ name: String) { self.name = name }
    init(loading n: Int) async {
        name = "async"
        for i in 0..<n { parts.append(await make(i)) }
        await finish()
    }
    init(failing n: Int) async throws {
        name = "failing"
        parts = [Probe(n)]
        if n % 2 == 1 { throw Bad() }
        await finish()
    }
    private func finish() { parts.append(Probe(-1)) }
    var count: Int { parts.count }
}
struct Bad: Error {}
func make(_ i: Int) async -> Probe { await Task.yield(); return Probe(i) }
func run(_ rounds: Int) async -> String {
    var bad = 0, threw = 0
    for r in 0..<rounds {
        if await Loader(loading: 5).count != 6 { bad += 1 }
        do { if try await Loader(failing: r).count != 2 { bad += 1 } } catch { threw += 1 }
        if Loader("x").name != "x" { bad += 1 }
    }
    return "bad \(bad) threw \(threw)"
}
