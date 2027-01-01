// The name of the standard library stands for the modules that come with it as well.
func later(_ d: Swift.Duration, _ t: Swift.Task<Int, Never>) async -> Int {
    try? await Swift.Task.sleep(for: d)
    return await t.value
}

extension Swift.Task where Success == Int, Failure == Never {
    func twice() async -> Int { await value * 2 }
}

@Swift.MainActor final class Counter {
    var count = 0
    func add(_ n: Int) -> Int { count += n; return count }
}

@Swift.MainActor func start() -> Counter { Counter() }
