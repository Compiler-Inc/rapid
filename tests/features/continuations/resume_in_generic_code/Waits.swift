enum Trouble: Error { case late(Int) }

func handedBack<Value: Sendable>(_ value: Value) async -> Value {
    await withUnsafeContinuation { $0.resume(returning: value) }
}

func checked<Value: Sendable>(_ value: Value) async -> Value {
    await withCheckedContinuation { $0.resume(returning: value) }
}

func perhaps<Value: Sendable>(_ value: Value?, else count: Int) async throws -> Value {
    try await withUnsafeThrowingContinuation { (slot: UnsafeContinuation<Value, any Error>) in
        if let value { slot.resume(returning: value) } else { slot.resume(throwing: Trouble.late(count)) }
    }
}

struct Keeper<Kept: Sendable>: Sendable {
    let kept: Kept

    func pass<Other: Sendable>(_ other: Other) async -> (Kept, Other) {
        let first = await withUnsafeContinuation { (slot: UnsafeContinuation<Kept, Never>) in slot.resume(returning: kept) }
        let second = await withUnsafeContinuation { (slot: UnsafeContinuation<Other, Never>) in slot.resume(returning: other) }
        return (first, second)
    }
}
