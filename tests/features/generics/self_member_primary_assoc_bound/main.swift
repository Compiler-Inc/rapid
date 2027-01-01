struct Sink {
    mutating func push<Chunks: AsyncSequence>(_ chunks: Chunks) async throws -> Int
        where Chunks.Element: Sequence<UInt8> {
        return 1
    }
    mutating func push<Bytes: AsyncSequence>(_ bytes: Bytes) async throws -> Int
        where Bytes.Element == UInt8 {
        return 2
    }
}
extension AsyncSequence where Self.Element: Sequence<UInt8>, Self: Sendable {
    func forward(to sink: inout Sink) async throws -> Int {
        try await sink.push(self)
    }
    func forwardTwice(to sink: inout Sink) async throws -> Int {
        try await self.forward(to: &sink)
    }
}
print("ok")
