func race() async -> [Outcome] {
    await withTaskGroup(of: Outcome.self) { group in
        group.addTask { await spinUntilCancelled(id: 21) }
        group.addTask { await checkEveryStep(id: 8) }
        group.addTask { await quick(id: 15) }
        var outcomes: [Outcome] = []
        if let first = await group.next() {
            outcomes.append(first)
        }
        group.cancelAll()
        let added = group.addTaskUnlessCancelled { await quick(id: 99) }
        var rest: [Outcome] = []
        while let next = await group.next() {
            rest.append(next)
        }
        rest.sort { $0.id < $1.id }
        outcomes += rest
        outcomes.append(Outcome(id: outcomes.count * 100, finished: added, reason: "added late"))
        return outcomes
    }
}

func cancelHandle() async -> [Bool] {
    let task = Task { await spinUntilCancelled(id: 3) }
    let before = task.isCancelled
    task.cancel()
    let outcome = await task.value
    return [before, task.isCancelled, outcome.finished, Task.isCancelled]
}
