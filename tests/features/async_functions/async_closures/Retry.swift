struct AttemptError: Error {
    let attempt: Int
}

func retry(_ limit: Int, _ body: @Sendable (Int) async throws -> String) async -> String {
    var failures = 0
    for attempt in 1...limit {
        do {
            let text = try await body(attempt)
            return "\(text) after \(failures)"
        } catch {
            failures += 1
        }
    }
    return "gave up after \(failures)"
}

typealias Step = @Sendable (Int) async -> Int

func chain(_ steps: [Step]) -> Step {
    return { start in
        var value = start
        for step in steps {
            value = await step(value)
        }
        return value
    }
}
