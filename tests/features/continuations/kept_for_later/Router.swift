actor Router {
    private var pending: [Int: CheckedContinuation<String, any Error>] = [:]
    private var next = 0
    struct Closed: Error {}
    func request(_ send: @Sendable (Int) -> Void) async throws -> String {
        next += 1
        let id = next
        return try await withCheckedThrowingContinuation { c in
            pending[id] = c
            send(id)
        }
    }
    func answer(_ id: Int, _ text: String) {
        guard let c = pending.removeValue(forKey: id) else { return }
        c.resume(returning: text)
    }
    func close() {
        for (_, c) in pending { c.resume(throwing: Closed()) }
        pending.removeAll()
    }
}
