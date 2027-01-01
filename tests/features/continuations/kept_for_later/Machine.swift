actor Machine {
    enum State { case idle, waiting(UnsafeContinuation<Int, any Error>), done(Int) }
    enum Wrong: Error { case busy }
    private var state = State.idle
    func value() async throws -> Int {
        switch state {
        case .done(let n): return n
        case .waiting: throw Wrong.busy
        case .idle: return try await withUnsafeThrowingContinuation { state = .waiting($0) }
        }
    }
    func finish(_ n: Int) {
        if case .waiting(let c) = state { c.resume(returning: n) }
        state = .done(n)
    }
    var isWaiting: Bool { if case .waiting = state { true } else { false } }
}
