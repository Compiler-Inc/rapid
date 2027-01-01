/// Closures given to functions that stay on the actor of their caller: with NonisolatedNonsendingByDefault every async function does.
func current(_ actor: isolated (any Actor)? = #isolation) async -> String { actor == nil ? "nobody" : actor === MainActor.shared ? "main" : "shop" }
func asked() async -> String { await current() }
func runs(_ f: () async -> String) async -> String { await f() }
func keeps(_ f: @escaping () async -> String) async -> String { await f() }
@concurrent func away() async -> String { await current() }

actor Shop {
    var sales = 0
    func used() async -> String { await runs { sales += 1; await Task.yield(); assertIsolated(); return "\(sales)" } }
    func unused() async -> String { await runs { await asked() } }
    func kept() async -> [String] {
        [await keeps { self.sales += 1; await Task.yield(); self.assertIsolated(); return "\(self.sales)" }, await keeps { await asked() }]
    }
    func byName() async -> [String] { [await runs(asked), await runs(away), await runs(up)] }
    func weakly() async -> String { await keeps { [weak self] in await self?.up() ?? "gone" } }
    func up() async -> String { sales += 1; assertIsolated(); return "up \(sales)" }
    func cancelled() async -> String { await withTaskCancellationHandler { await asked() } onCancel: { } }
}

@MainActor func onMain() async -> [String] {
    [await runs { MainActor.assertIsolated(); return await asked() }, await runs { await asked() }, await runs(away)]
}

func grouped() async -> Int {
    await withTaskGroup(of: Int.self) { group in
        for i in 0..<200 {
            group.addTask { let shop = Shop(); _ = await shop.used(); return i + (await shop.used() == "2" ? 1 : 0) }
        }
        var sum = 0
        for await one in group { sum += one }
        return sum
    }
}

public func report() async -> [String] {
    let shop = Shop()
    var lines = [await shop.used(), await shop.unused()]
    lines += await shop.kept()
    lines += await shop.byName()
    lines += [await shop.weakly(), await shop.cancelled()]
    lines += await onMain()
    lines += [await asked(), await runs { await asked() }, "\(await grouped())"]
    return lines
}
