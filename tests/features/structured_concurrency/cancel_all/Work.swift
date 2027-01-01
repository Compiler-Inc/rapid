func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let r = await withTaskGroup(of: Int.self) { g -> Int in
            for i in 0..<10 { g.addTask { while !Task.isCancelled { await Task.yield() }; return i } }
            let first = g.addTaskUnlessCancelled { 100 }
            g.cancelAll()
            let second = g.addTaskUnlessCancelled { 1000 }
            var s = 0
            for await v in g { s += v }
            return s + (first ? 0 : 5) + (second ? 7 : 0) + (g.isCancelled ? 0 : 9)
        }
        if r != 145 { bad += 1 }
        let t = Task { await withTaskGroup(of: Bool.self) { g -> Int in
            for _ in 0..<5 { g.addTask { while !Task.isCancelled { await Task.yield() }; return true } }
            var n = 0
            for await v in g where v { n += 1 }
            return n
        } }
        await Task.yield()
        t.cancel()
        if await t.value != 5 { bad += 1 }
    }
    return "bad \(bad)"
}
