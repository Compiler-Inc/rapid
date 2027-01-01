func handled<T: Sendable>(_ x: T, _ fail: Bool) async throws -> T {
    let kept = x
    return try await withTaskCancellationHandler {
        let inner = await pass(kept)
        if fail { throw CancellationError() }
        return inner
    } onCancel: { }
}
