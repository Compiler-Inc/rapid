struct Nope: Error { let p: Probe }
func start<T: Sendable>(_ v: T, fail: Bool = false) -> Task<T, any Error> { Task { await Task.yield(); if fail { throw Nope(p: Probe(9)) }; return v } }
func start2<T: Sendable, U: Sendable>(_ a: @escaping @Sendable () async -> T, _ f: @escaping @Sendable (T) async -> U) -> Task<U, Never> { Task { let t = Task { await a() }; return await f(t.value) } }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        do {
            if try await start(r).value != r { bad += 1 }
            if try await start("a\(r)").value != "a\(r)" { bad += 1 }
            if try await start((r, "b", Probe(r))).value.2.id != r { bad += 1 }
            if try await start([r: "x"]).value[r] != "x" { bad += 1 }
        } catch { bad += 1 }
        do { _ = try await start(r, fail: true).value; bad += 1 } catch let n as Nope { if n.p.id != 9 { bad += 1 } } catch { bad += 1 }
        if await start2({ Probe(r) }, { p in await Task.yield(); return "\(p.id)" }).value != "\(r)" { bad += 1 }
        let shared = start2({ [r, r + 1] }, { $0.count })
        async let one = shared.value
        async let two = shared.value
        if await one + two != 4 { bad += 1 }
    }
    return "bad \(bad)"
}
