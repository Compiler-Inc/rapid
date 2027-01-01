protocol TraceItem: Sendable {
    func score() -> Int
}

protocol TraceRunner: Sendable {
    associatedtype Item: TraceItem
    func withItem<T>(_ label: String, _ body: (Self.Item) async throws -> T) async rethrows -> T
    func withItemSync<T>(_ body: (Self.Item) throws -> T) rethrows -> T
}

struct ConcreteItem: TraceItem {
    let base: Int
    func score() -> Int { base }
}

struct ConcreteRunner: TraceRunner {
    typealias Item = ConcreteItem
    func withItem<T>(_ label: String, _ body: (ConcreteItem) async throws -> T) async rethrows -> T {
        try await body(ConcreteItem(base: label.count * 10 + 2))
    }
    func withItemSync<T>(_ body: (ConcreteItem) throws -> T) rethrows -> T {
        try body(ConcreteItem(base: 7))
    }
}

enum SampleError: Error { case failed }

func runSync(_ r: any TraceRunner) -> Int {
    r.withItemSync { item in item.score() }
}

func runAsync(_ r: any TraceRunner) async -> Int {
    await r.withItem("abcd") { item in item.score() }
}

func runAsyncThrow(_ r: any TraceRunner) async -> Int {
    do {
        return try await r.withItem("x") { _ in throw SampleError.failed }
    } catch {
        return -1
    }
}

func runAsyncValue(_ r: any TraceRunner) async throws -> Int {
    let op: (any TraceItem) async throws -> Int = { item in item.score() + 1 }
    return try await r.withItem("ab", op)
}

let runner: any TraceRunner = ConcreteRunner()
print(runSync(runner))
print(await runAsync(runner))
print(await runAsyncThrow(runner))
print(try await runAsyncValue(runner))
