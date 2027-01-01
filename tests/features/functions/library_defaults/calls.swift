import Foundation

/// The defaults that are left out belong to generic functions of libraries.
func wait(_ duration: Duration) async throws -> Bool {
    let clock = ContinuousClock()
    let start = clock.now
    try await Task.sleep(for: duration)
    return clock.now - start >= duration
}

func until(_ duration: Duration) async throws -> Bool {
    let end = ContinuousClock.now + duration
    try await Task.sleep(until: end)
    return ContinuousClock.now >= end
}

func stopped() async -> String {
    let task = Task {
        try await Task.sleep(for: .seconds(60))
        return "slept"
    }
    task.cancel()
    do { return try await task.value } catch is CancellationError { return "cancelled" } catch { return "other" }
}

func pieces(_ text: String) -> [Substring] {
    text.split(separator: ",")
}

func joined(_ words: [String]) -> String { words.joined() }

func date(_ seconds: Double) -> String {
    Date(timeIntervalSince1970: seconds).ISO8601Format()
}
