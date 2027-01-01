/// Sleeping for a time, on the clock that the function takes when none is named.
public func slept() async -> [String] {
    let clock = ContinuousClock(), before = clock.now
    try? await Task.sleep(for: .milliseconds(20))
    var lines = ["\(clock.now - before >= .milliseconds(20))"]
    let long = Task { try await Task.sleep(for: .seconds(100)) }
    long.cancel()
    do { try await long.value; lines.append("no error") } catch { lines.append("\(error)") }
    let short = Task { () -> Int in try await Task.sleep(for: .milliseconds(1)); return 7 }
    lines.append("\((try? await short.value) ?? -1)")
    return lines
}

public func many() async -> Int {
    await withTaskGroup(of: Int.self) { group in
        for i in 0..<100 { group.addTask { try? await Task.sleep(for: .milliseconds(i % 7)); return 1 } }
        var sum = 0
        for await one in group { sum += one }
        return sum
    }
}
