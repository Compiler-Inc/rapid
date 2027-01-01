import Dispatch

protocol Reader: Actor {
    func withValue<T>(_ body: @Sendable (Int) async throws -> T) async throws -> T
}

actor FixedReader: Reader {
    let base: Int
    init(base: Int) { self.base = base }
    func withValue<T: Sendable>(_ body: (Int) async throws -> T) async throws -> T {
        try await body(base)
    }
}

func useReader(_ r: any Reader) async throws -> Int {
    try await r.withValue { $0 + 5 }
}

func run() {
    let box = FixedReader(base: 37)
    let done = DispatchSemaphore(value: 0)
    nonisolated(unsafe) var result = 0
    Task {
        result = (try? await useReader(box)) ?? -1
        done.signal()
    }
    done.wait()
    print(result)
}
