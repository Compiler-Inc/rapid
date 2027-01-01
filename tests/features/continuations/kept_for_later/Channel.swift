actor Channel<Element: Sendable> {
    private var buffer: [Element] = []
    private var takers: [CheckedContinuation<Element?, Never>] = []
    private var closed = false
    func send(_ e: Element) {
        if takers.isEmpty { buffer.append(e) } else { takers.removeFirst().resume(returning: e) }
    }
    func receive() async -> Element? {
        if !buffer.isEmpty { return buffer.removeFirst() }
        if closed { return nil }
        return await withCheckedContinuation { takers.append($0) }
    }
    func close() { closed = true; for t in takers { t.resume(returning: nil) }; takers = [] }
}
