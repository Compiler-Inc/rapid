struct Reader: Sendable {
    var limit: Int = 1
    func count<S: AsyncSequence & Sendable>(from seq: S) async throws -> Int where S.Element == UInt8 {
        var n = 0
        for try await _ in seq {
            n += 1
            if n >= limit { break }
        }
        return n
    }
}

struct ByteSeq: AsyncSequence, Sendable {
    typealias Element = UInt8
    let bytes: [UInt8]
    struct Iter: AsyncIteratorProtocol {
        let bytes: [UInt8]
        var idx = 0
        mutating func next() async -> UInt8? {
            guard idx < bytes.count else { return nil }
            defer { idx += 1 }
            return bytes[idx]
        }
    }
    func makeAsyncIterator() -> Iter { Iter(bytes: bytes) }
}

class ClassIter: AsyncSequence, AsyncIteratorProtocol {
    typealias Element = Int
    var left: Int
    init(_ n: Int) { self.left = n }
    func makeAsyncIterator() -> ClassIter { self }
    func next() async -> Int? {
        guard left > 0 else { return nil }
        left -= 1
        return left
    }
}

actor ActorSeq<S: AsyncSequence & Sendable>: AsyncSequence, AsyncIteratorProtocol, @unchecked Sendable where S.Element == UInt8 {
    typealias Element = Int
    private let stream: S
    private let reader: Reader
    private var done = false
    init(stream: S, reader: Reader) {
        self.stream = stream
        self.reader = reader
    }
    nonisolated func makeAsyncIterator() -> ActorSeq { self }
    func next() async throws -> Int? {
        guard !done else { return nil }
        done = true
        let task = Task { try await reader.count(from: stream) }
        return try await task.value
    }
}

func runActorSeq() async -> [Int] {
    var out: [Int] = []
    let seq = ActorSeq(stream: ByteSeq(bytes: [1, 2, 3]), reader: Reader(limit: 2))
    do {
        for try await v in seq { out.append(v) }
    } catch {
        out.append(-1)
    }
    return out
}

func runClassIter() async -> [Int] {
    var out: [Int] = []
    for await v in ClassIter(3) { out.append(v) }
    return out
}
