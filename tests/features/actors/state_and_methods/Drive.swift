func drive(_ counter: Counter, names: [String]) async -> [Int] {
    var totals: [Int] = []
    for name in names {
        totals.append(await counter.advance(name))
    }
    await counter.reverse()
    totals.append(await counter.advance("back"))
    return totals
}

func hammer(_ counter: Counter, times: Int) async -> Int {
    await withTaskGroup(of: Void.self) { group in
        for _ in 0..<times {
            group.addTask { _ = await counter.advance("") }
        }
    }
    return await counter.total
}
