enum Ctx {
    @TaskLocal static var id = -1
    @TaskLocal static var probe: Probe?
}
func read() async -> Int { await Task.yield(); return Ctx.id }
func deep(_ n: Int) async -> Bool {
    if n == 0 { return Ctx.id == 0 }
    return await Ctx.$id.withValue(n - 1) { await Task.yield(); return await deep(n - 1) } && Ctx.id == n
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let ok = await Ctx.$id.withValue(r) { () async -> Bool in
            await Ctx.$probe.withValue(Probe(r)) {
                async let a = read()
                let t = Task { await read() }
                let d = Task.detached { await read() }
                let g = await withTaskGroup(of: Int.self) { g in
                    for _ in 0..<8 { g.addTask { await read() + (Ctx.probe?.id ?? 1000) } }
                    var s = 0
                    for await v in g { s += v }
                    return s
                }
                let x = await a, y = await t.value, z = await d.value
                return x == r && y == r && z == -1 && g == 16 * r
            }
        }
        if !ok || Ctx.id != -1 || Ctx.probe != nil { bad += 1 }
        if await !Ctx.$id.withValue(10, operation: { await deep(10) }) { bad += 1 }
        let s = Ctx.$id.withValue(4) { Ctx.id + 1 }
        if s != 5 { bad += 1 }
        do { try Ctx.$id.withValue(9) { throw CancellationError() } } catch { if Ctx.id != -1 { bad += 1 } }
    }
    return "bad \(bad)"
}
