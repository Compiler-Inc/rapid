extension Desk {
    nonisolated var unownedExecutor: UnownedSerialExecutor { MainActor.sharedUnownedExecutor }
}
@MainActor func onMain(_ d: Desk) async -> Int {
    var sum = 0
    for _ in 0..<3 { sum += await d.add() }
    return sum
}
