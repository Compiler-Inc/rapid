actor Collector {
    func sum<S: AsyncSequence & Sendable>(_ seq: S) async throws -> Int where S.Element == Int {
        var total = 0
        for try await value in seq {
            total += value
        }
        return total
    }
}
